#include "SparseSolver.hpp"

#include <cmath>

namespace mfa::split
{
    void CsrMatrix::Multiply(const std::vector<double> &x, std::vector<double> &result) const
    {
        const auto rows = Rows();
        result.resize(rows);
        for (std::size_t row = 0; row < rows; ++row)
        {
            double sum = 0.0;
            for (auto entry = rowStart[row]; entry < rowStart[row + 1]; ++entry)
            {
                sum += values[entry] * x[columns[entry]];
            }
            result[row] = sum;
        }
    }

    namespace
    {
        double DotProduct(const std::vector<double> &a, const std::vector<double> &b)
        {
            double sum = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                sum += a[i] * b[i];
            }
            return sum;
        }
    } // namespace

    SolveResult SolveConjugateGradient(const CsrMatrix &matrix, const std::vector<double> &b, std::vector<double> &x,
                                       double tolerance, int maxIterations)
    {
        const auto rows = matrix.Rows();
        SolveResult result;

        // Jacobi preconditioner: the inverse of the diagonal.
        std::vector<double> inverseDiagonal(rows, 1.0);
        for (std::size_t row = 0; row < rows; ++row)
        {
            for (auto entry = matrix.rowStart[row]; entry < matrix.rowStart[row + 1]; ++entry)
            {
                if (matrix.columns[entry] == row && matrix.values[entry] != 0.0)
                {
                    inverseDiagonal[row] = 1.0 / matrix.values[entry];
                }
            }
        }

        std::vector<double> residual(rows), z(rows), direction(rows), product(rows);
        matrix.Multiply(x, product);
        for (std::size_t i = 0; i < rows; ++i)
        {
            residual[i] = b[i] - product[i];
            z[i] = inverseDiagonal[i] * residual[i];
        }
        direction = z;

        const double bNorm = std::sqrt(DotProduct(b, b));
        const double scale = bNorm > 0.0 ? bNorm : 1.0;
        double rz = DotProduct(residual, z);
        result.relativeResidual = std::sqrt(DotProduct(residual, residual)) / scale;

        while (result.iterations < maxIterations && result.relativeResidual > tolerance)
        {
            matrix.Multiply(direction, product);
            const double curvature = DotProduct(direction, product);
            if (curvature <= 0.0)
            {
                break; // not positive definite along this direction; keep what we have
            }
            const double alpha = rz / curvature;
            for (std::size_t i = 0; i < rows; ++i)
            {
                x[i] += alpha * direction[i];
                residual[i] -= alpha * product[i];
                z[i] = inverseDiagonal[i] * residual[i];
            }
            const double rzNext = DotProduct(residual, z);
            const double beta = rzNext / rz;
            rz = rzNext;
            for (std::size_t i = 0; i < rows; ++i)
            {
                direction[i] = z[i] + beta * direction[i];
            }
            ++result.iterations;
            result.relativeResidual = std::sqrt(DotProduct(residual, residual)) / scale;
        }
        result.converged = result.relativeResidual <= tolerance;
        return result;
    }

} // namespace mfa::split
