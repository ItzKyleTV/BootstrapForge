#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>

#include <optional>

namespace BootstrapForge::Client::Build
{
    // Resolve only the CLI paired with the current staged or build-tree client.
    // In both layouts the GUI is client-package/<configuration> and the CLI is
    // bin/<same configuration> beneath their shared package/build root.
    inline std::optional<QString> ResolveBundledCliExecutable(
        const QString& clientDirectory)
    {
        const QDir applicationDirectory(clientDirectory);
        if (!applicationDirectory.isAbsolute() ||
            !applicationDirectory.exists())
        {
            return std::nullopt;
        }

        const QString configuration = applicationDirectory.dirName();
        if (configuration != QStringLiteral("Debug") &&
            configuration != QStringLiteral("Release"))
        {
            return std::nullopt;
        }

        const QFileInfo clientExecutable(
            applicationDirectory.filePath(
                QStringLiteral("BootstrapForge.Client.exe")));
        if (!clientExecutable.isFile())
        {
            return std::nullopt;
        }

        QDir packageRoot(applicationDirectory);
        if (!packageRoot.cdUp() ||
            packageRoot.dirName() != QStringLiteral("client-package") ||
            !packageRoot.cdUp())
        {
            return std::nullopt;
        }

#ifdef Q_OS_WIN
        const QString cliName = QStringLiteral("BootstrapForgeCLI.exe");
#else
        const QString cliName = QStringLiteral("BootstrapForgeCLI");
#endif
        const QFileInfo cliExecutable(packageRoot.filePath(
            QStringLiteral("bin/") + configuration +
            QLatin1Char('/') + cliName));
        if (!cliExecutable.isFile())
        {
            return std::nullopt;
        }

        return cliExecutable.absoluteFilePath();
    }
}
