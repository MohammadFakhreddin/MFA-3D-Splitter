#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mfa::split
{
    // A square sparse matrix in compressed sparse row form. Row r owns entries [rowStart[r], rowStart[r + 1]).
    struct CsrMatrix
    {
        std::vector<std::uint32_t> rowStart; // size rows + 1
        std::vector<std::uint32_t> columns;
        std::vector<double> values;

        [[nodiscard]] std::size_t Rows() const { return rowStart.empty() ? 0 : rowStart.size() - 1; }
        void Multiply(const std::vector<double> &x, std::vector<double> &result) const;
    };

    struct SolveResult
    {
        int iterations = 0;
        double relativeResidual = 0.0;
        bool converged = false;
    };

    // Solves A x = b for symmetric positive definite A with Jacobi-preconditioned conjugate gradients.
    // x holds the initial guess on entry and the solution on return.
    SolveResult SolveConjugateGradient(const CsrMatrix &matrix, const std::vector<double> &b, std::vector<double> &x,
                                       double tolerance, int maxIterations);

} // namespace mfa::split
