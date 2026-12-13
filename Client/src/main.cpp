#include <BootstrapForge/Client/UI/MainWindow.hpp>

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QResource>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <string_view>
#include <optional>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <array>
#endif

namespace
{
#ifdef _WIN32
    // Observe the actual loaded image rather than only searching for a DLL.
    bool LoadedFromPackage(const wchar_t* releaseName, const wchar_t* debugName,
        const QString& relativeDirectory)
    {
        auto module = GetModuleHandleW(releaseName);
        if (!module) module = GetModuleHandleW(debugName);
        if (!module) return false;
        std::array<wchar_t, 32768> path{};
        const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return false;
        const auto actual = QFileInfo(QString::fromWCharArray(path.data(),
            static_cast<qsizetype>(length))).canonicalPath();
        const auto expected = QFileInfo(QDir(QCoreApplication::applicationDirPath())
            .filePath(relativeDirectory)).canonicalFilePath();
        return !actual.isEmpty() && !expected.isEmpty() &&
            actual.compare(expected, Qt::CaseInsensitive) == 0;
    }
#endif
}

int main(
    int argc,
    char* argv[])
{
    const bool smoke = argc == 2 && std::string_view(argv[1]) == "--startup-smoke";
    Q_INIT_RESOURCE(bootstrapforge);

    // Only smoke mode redirects preferences, before MainWindow can read or
    // update recent projects. The temporary directory outlives the window.
    std::optional<QTemporaryDir> isolatedSettings;
    if (smoke)
    {
        isolatedSettings.emplace();
        if (!isolatedSettings->isValid()) return 7;
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, isolatedSettings->path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, isolatedSettings->path());
    }

    QApplication application(
        argc,
        argv);
    const QIcon applicationIcon(
        QStringLiteral(":/BootstrapForge/bootstrapforge-tree.png"));
    application.setWindowIcon(applicationIcon);

    BootstrapForge::Client::UI::MainWindow
        mainWindow;
    mainWindow.setWindowIcon(applicationIcon);

    if (smoke)
    {
#ifdef _WIN32
        if (application.platformName() != QStringLiteral("windows") ||
            !LoadedFromPackage(L"Qt6Core.dll", L"Qt6Cored.dll", QStringLiteral(".")) ||
            !LoadedFromPackage(L"Qt6Gui.dll", L"Qt6Guid.dll", QStringLiteral(".")) ||
            !LoadedFromPackage(L"Qt6Widgets.dll", L"Qt6Widgetsd.dll", QStringLiteral(".")) ||
            !LoadedFromPackage(L"qwindows.dll", L"qwindowsd.dll", QStringLiteral("platforms")))
            return 7;
#else
        return 7;
#endif
        if (applicationIcon.isNull() || applicationIcon.pixmap(32, 32).isNull() ||
            mainWindow.centralWidget() == nullptr ||
            mainWindow.windowTitle() != QStringLiteral("BootstrapForge"))
            return 7;
        // Real widget construction and a native event-loop turn; never open
        // a project, invoke tools, or expose an interactive edit session.
        bool eventLoopReached = false;
        QTimer::singleShot(0, &application, [&] {
            eventLoopReached = true;
            application.exit(0);
        });
        const int result = application.exec();
        if (result != 0 || !eventLoopReached) return 7;
        std::puts("BOOTSTRAPFORGE_STARTUP_SMOKE_OK");
        std::fflush(stdout);
        return 0;
    }

    mainWindow.show();

    return application.exec();
}
