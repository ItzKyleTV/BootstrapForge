#pragma once

#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace BootstrapForge::Client::Build
{
    inline constexpr int MinimumRunAllTestsParallelism = 1;
    inline constexpr int MaximumRunAllTestsParallelism = 256;

    namespace Detail
    {
        [[nodiscard]]
        inline QStringList MakeCTestRunArguments(
            const QString& buildDirectory,
            bool runAll,
            const QString& testName,
            int maximumParallelTests)
        {
            QStringList arguments{
                QStringLiteral("--test-dir"), buildDirectory,
                QStringLiteral("--build-config"), QStringLiteral("Debug"),
                QStringLiteral("--output-on-failure")
            };

            if (runAll)
            {
                arguments << QStringLiteral("--parallel")
                          << QString::number(maximumParallelTests);
            }
            else
            {
                arguments << QStringLiteral("--tests-regex")
                          << QStringLiteral("^%1$").arg(
                              QRegularExpression::escape(testName));
            }

            return arguments;
        }
    }
}
