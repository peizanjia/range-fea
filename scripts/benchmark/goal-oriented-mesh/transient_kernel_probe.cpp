// Production Newmark kernel qualification with caller-assembled free TRI3 DOFs.
// This probe does not exercise RModel assembly, BC mapping or payload publication.
#include <rbl_error.h>
#include <rbl_logger.h>
#include <rstructural_dynamics_integrator.h>
#include <QCoreApplication>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
void validatePositiveDefinite(const RSparseMatrix &matrix, const char *name)
{
    const uint n = matrix.getNRows();
    double scale = 1e-300;
    for (uint i = 0; i < n; ++i) scale = std::max(scale, std::abs(matrix.findValue(i, i)));
    // A small bounded dense Cholesky validates CG's SPD precondition without
    // replacing any of the production solves or modifying their input matrix.
    std::vector<long double> lower(std::size_t(n) * n, 0.0L);
    for (uint i = 0; i < n; ++i)
        for (uint j = 0; j <= i; ++j)
        {
            const double a = matrix.findValue(i, j), b = matrix.findValue(j, i);
            if (!std::isfinite(a) || !std::isfinite(b)
                || std::abs(a - b) > 1e-12 * std::max({scale, std::abs(a), std::abs(b)}))
                throw std::runtime_error(std::string(name) + " must be finite and symmetric with both triangles supplied");
            long double value = a;
            for (uint k = 0; k < j; ++k)
                value -= lower[std::size_t(i) * n + k] * lower[std::size_t(j) * n + k];
            if (i == j)
            {
                if (!std::isfinite(value) || value <= 0.0L)
                    throw std::runtime_error(std::string(name) + " must be positive definite");
                lower[std::size_t(i) * n + j] = std::sqrt(value);
            }
            else
            {
                value /= lower[std::size_t(j) * n + j];
                if (!std::isfinite(value))
                    throw std::runtime_error(std::string(name) + " has an invalid Cholesky factor");
                lower[std::size_t(i) * n + j] = value;
            }
        }
}

RSparseMatrix readMatrix(std::istream &input, uint n, std::uint64_t entries, const char *name)
{
    RSparseMatrix matrix;
    matrix.setNRows(n);
    for (std::uint64_t entry = 0; entry < entries; ++entry)
    {
        long long row, column;
        double value;
        input >> row >> column >> value;
        if (row < 0 || column < 0 || row >= n || column >= n || !std::isfinite(value))
            throw std::runtime_error(std::string(name) + " has an invalid triplet");
        matrix.addValue(static_cast<uint>(row), static_cast<uint>(column), value);
        if (!std::isfinite(matrix.findValue(static_cast<uint>(row), static_cast<uint>(column))))
            throw std::runtime_error(std::string(name) + " triplet accumulation overflows");
    }
    validatePositiveDefinite(matrix, name);
    return matrix;
}

void writeState(std::ostream &output, std::uint64_t step, const RStructuralDynamicsState &state, uint n)
{
    if (!std::isfinite(state.time) || state.q.size() != n || state.v.size() != n || state.a.size() != n)
        throw std::runtime_error("Integrator returned an invalid state shape or time");
    for (uint dof = 0; dof < n; ++dof)
    {
        if (!std::isfinite(state.q[dof]) || !std::isfinite(state.v[dof]) || !std::isfinite(state.a[dof]))
            throw std::runtime_error("Integrator returned a nonfinite state");
        output << step << ',' << state.time << ',' << dof << ',' << state.q[dof] << ','
               << state.v[dof] << ',' << state.a[dof] << '\n';
    }
}

void run(const std::string &inputPath, const std::string &outputPath)
{
    std::ifstream input(inputPath);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    long long inputN, inputSteps, massEntries, stiffnessEntries;
    double dt;
    input >> inputN >> dt >> inputSteps >> massEntries >> stiffnessEntries;
    if (inputN < 1 || inputN > 450 || inputSteps < 1 || inputSteps > 1600
        || !std::isfinite(dt) || dt <= 0.0 || !std::isfinite(dt * inputSteps)
        || massEntries < 1 || stiffnessEntries < 1
        || massEntries > inputN * inputN || stiffnessEntries > inputN * inputN)
        throw std::runtime_error("Expected n in [1,450], steps in [1,1600], finite positive dt and matrix counts in [1,n*n]");
    const uint n = static_cast<uint>(inputN);
    const auto steps = static_cast<std::uint64_t>(inputSteps);
    const double omega = 2.0 * std::acos(-1.0);
    if (!std::isfinite(omega * (dt * inputSteps)))
        throw std::runtime_error("Final sine phase is not finite");
    // Validate the complete representable clock before starting any solves.
    double preceding = 0.0;
    for (std::uint64_t step = 1; step <= steps; ++step)
    {
        const double time = double(step) * dt;
        if (!std::isfinite(time) || time <= preceding)
            throw std::runtime_error("Canonical time grid is not finite and strictly increasing");
        preceding = time;
    }
    RRVector amplitude(n, 0.0), initialVelocity(n, 0.0);
    for (uint i = 0; i < n; ++i)
    {
        input >> amplitude[i] >> initialVelocity[i];
        if (!std::isfinite(amplitude[i]) || !std::isfinite(initialVelocity[i]))
            throw std::runtime_error("Expected finite force amplitude and initial velocity");
    }
    const auto mass = readMatrix(input, n, static_cast<std::uint64_t>(massEntries), "Mass");
    const auto stiffness = readMatrix(input, n, static_cast<std::uint64_t>(stiffnessEntries), "Stiffness");
    input.exceptions(std::ios::badbit);
    input >> std::ws;
    if (input.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Unexpected trailing kernel input data");
    input.close();

    RSparseMatrix damping;
    damping.setNRows(n);
    RMatrixSolverConf solver(RMatrixSolverConf::CG);
    solver.setNInnerIterations(2000);
    solver.setNOuterIterations(2000);
    solver.setSolverCvgValue(1e-12);
    solver.setOutputFrequency(1);
    RStructuralDynamicsIntegrator::Options options;
    options.method = RStructuralDynamicsIntegrator::Method::NewmarkAverageAcceleration;
    RStructuralDynamicsIntegrator integrator(mass, damping, stiffness, solver, options,
        [amplitude, omega](double time, const RStructuralDynamicsState &, RRVector &force)
        {
            const double sine = std::sin(omega * time);
            for (uint i = 0; i < amplitude.size(); ++i) force[i] = amplitude[i] * sine;
        });
    RLogger::info("kernel step: 0 of %llu | time = %.17g | initialization\n",
                  static_cast<unsigned long long>(steps), 0.0);
    integrator.initialize(RRVector(n, 0.0), initialVelocity, 0.0);
    std::ofstream output(outputPath);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << "step,time,dof,q,v,a\n" << std::setprecision(17);
    writeState(output, 0, integrator.acceptedState(), n);
    for (std::uint64_t step = 1; step <= steps; ++step)
    {
        const double expectedTime = double(step) * dt;
        RLogger::info("kernel step: %llu of %llu | time = %.17g\n",
                      static_cast<unsigned long long>(step), static_cast<unsigned long long>(steps), expectedTime);
        integrator.trialStepOnGrid(0.0, step, dt);
        integrator.acceptStep();
        const auto &state = integrator.acceptedState();
        if (state.time != expectedTime)
            throw std::runtime_error("Accepted kernel time differs from the canonical grid");
        writeState(output, step, state, n);
    }
    output.close();
}
}

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    RLogger::getInstance().setLevel(R_LOG_LEVEL_DETAIL);
    try
    {
        if (argc != 3)
            throw std::runtime_error("Usage: transient_kernel_probe INPUT OUTPUT");
        if (QString::fromLocal8Bit(argv[1]) == QString::fromLocal8Bit(argv[2]))
            throw std::runtime_error("Kernel input and output paths must differ");
        if (QFileInfo::exists(QString::fromLocal8Bit(argv[2])))
            throw std::runtime_error("Kernel output already exists");
        run(argv[1], argv[2]);
    }
    catch (const RError &error)
    {
        std::cerr << error.getMessage().toStdString() << '\n';
        return 1;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
