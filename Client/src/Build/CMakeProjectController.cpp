#include <BootstrapForge/Client/Build/CMakeProjectController.hpp>
#include <BootstrapForge/Client/Build/CTestRunArguments.hpp>

#include <QByteArray>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>

#include <algorithm>

#ifndef BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX
#define BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX ""
#endif

namespace BootstrapForge::Client::Build
{
    namespace
    {
        QString CompiledQt6CMakeDirectory()
        {
            const QByteArray encodedPath = QByteArray::fromHex(
                QByteArray(BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX));
            return QString::fromUtf8(encodedPath.constData(), encodedPath.size());
        }
    }

    CMakeProjectController::CMakeProjectController(
        QObject* parent)
        :
        QObject(parent),
        m_process(new QProcess(this))
    {
        connect(
            m_process,
            &QProcess::readyReadStandardOutput,
            this,
            &CMakeProjectController::ConsumeProcessOutput);

        connect(
            m_process,
            &QProcess::readyReadStandardError,
            this,
            &CMakeProjectController::ConsumeProcessOutput);

        connect(
            m_process,
            qOverload<int, QProcess::ExitStatus>(
                &QProcess::finished),
            this,
            [this](int exitCode, QProcess::ExitStatus exitStatus)
            {
                OnProcessFinished(
                    exitCode,
                    static_cast<int>(exitStatus));
            });

        connect(
            m_process,
            &QProcess::errorOccurred,
            this,
            [this](QProcess::ProcessError error)
            {
                if (error == QProcess::FailedToStart)
                {
                    OnProcessError();
                }
            });
    }

    void CMakeProjectController::SetProjectRoot(
        const QString& path)
    {
        if (m_busy)
        {
            return;
        }

        const QFileInfo directoryInfo(path);
        m_projectRoot = directoryInfo.exists() && directoryInfo.isDir()
            ? QDir::cleanPath(directoryInfo.absoluteFilePath())
            : QString{};

        m_pendingTestName.clear();
        m_testExecutablePaths.clear();
        m_discoveredTestNames.clear();
        m_testExecutablesByName.clear();
        emit TestsDiscovered({});
    }

    QString CMakeProjectController::ProjectRoot() const
    {
        return m_projectRoot;
    }

    QString CMakeProjectController::BuildDirectory() const
    {
        if (m_projectRoot.isEmpty())
        {
            return {};
        }

        return QDir(m_projectRoot).filePath(
            QStringLiteral(".bootstrapforge/build"));
    }

    QString CMakeProjectController::ToolchainReadinessReport() const
    {
        QStringList lines;
        lines << QStringLiteral("BootstrapForge toolchain readiness")
              << QString{};

        const auto describeTool = [&lines](const QString& label, const QString& path)
        {
            if (path.isEmpty())
            {
                lines << QStringLiteral("%1: NOT FOUND").arg(label);
                return;
            }

            QString version = QStringLiteral("version unavailable");
            QProcess process;
            process.start(path, {QStringLiteral("--version")});
            if (process.waitForStarted(1500) && process.waitForFinished(2500) &&
                process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
            {
                const QString output = QString::fromLocal8Bit(
                    process.readAllStandardOutput() + process.readAllStandardError()).trimmed();
                if (!output.isEmpty())
                {
                    version = output.section(QLatin1Char('\n'), 0, 0);
                }
            }
            else if (process.state() != QProcess::NotRunning)
            {
                process.kill();
                process.waitForFinished(500);
            }
            lines << QStringLiteral("%1: %2\n  %3")
                .arg(label, version, QDir::toNativeSeparators(path));
        };

        const QString cmake = CMakeExecutable();
        const QString ctest = CTestExecutable();
        describeTool(QStringLiteral("CMake"), cmake);
        describeTool(QStringLiteral("CTest"), ctest);

        QSettings settings(
            QSettings::IniFormat,
            QSettings::UserScope,
            QStringLiteral("BootstrapForge"),
            QStringLiteral("BootstrapForge.Client"));
        QString qtDirectory = settings.value(
            QStringLiteral("tools/qt6CMakeDirectory")).toString();
        if (qtDirectory.isEmpty())
        {
            qtDirectory = CompiledQt6CMakeDirectory();
        }
        const bool qtAvailable = !qtDirectory.isEmpty() && QFileInfo(
            QDir(qtDirectory).filePath(QStringLiteral("Qt6Config.cmake"))).isFile();
        lines << QStringLiteral("Qt 6.11 CMake package: %1")
            .arg(qtAvailable ? QStringLiteral("found") : QStringLiteral("NOT FOUND"));
        if (!qtDirectory.isEmpty())
        {
            lines << QStringLiteral("  %1")
                .arg(QDir::toNativeSeparators(qtDirectory));
        }

        lines << QString{};
        if (m_projectRoot.isEmpty())
        {
            lines << QStringLiteral("Project: no project is open.");
            return lines.join(QLatin1Char('\n'));
        }

        lines << QStringLiteral("Project: %1")
            .arg(QDir::toNativeSeparators(m_projectRoot));
        lines << QStringLiteral("CMakeLists.txt: %1")
            .arg(QFileInfo(QDir(m_projectRoot).filePath(QStringLiteral("CMakeLists.txt"))).isFile()
                ? QStringLiteral("found") : QStringLiteral("NOT FOUND"));
        lines << QStringLiteral("Build directory: %1")
            .arg(QDir::toNativeSeparators(BuildDirectory()));

        const QString cachePath = QDir(BuildDirectory()).filePath(QStringLiteral("CMakeCache.txt"));
        QFile cache(cachePath);
        if (!cache.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            lines << QStringLiteral("Configured build: NOT FOUND; use Check CMake first.");
            return lines.join(QLatin1Char('\n'));
        }

        QString generator;
        QString compiler;
        QString projectQtDirectory;
        QString windowsSdkVersion;
        QTextStream stream(&cache);
        while (!stream.atEnd())
        {
            const QString line = stream.readLine();
            const auto readCacheValue = [&line](const QString& key)
            {
                return line.startsWith(key) ? line.section(QLatin1Char('='), 1) : QString{};
            };
            if (line.startsWith(QStringLiteral("CMAKE_GENERATOR:")))
            {
                generator = readCacheValue(QStringLiteral("CMAKE_GENERATOR:"));
            }
            else if (line.startsWith(QStringLiteral("CMAKE_CXX_COMPILER:")))
            {
                compiler = readCacheValue(QStringLiteral("CMAKE_CXX_COMPILER:"));
            }
            else if (line.startsWith(QStringLiteral("Qt6_DIR:")))
            {
                projectQtDirectory = readCacheValue(QStringLiteral("Qt6_DIR:"));
            }
            else if (line.startsWith(QStringLiteral("CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION:")))
            {
                windowsSdkVersion = readCacheValue(
                    QStringLiteral("CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION:"));
            }
        }

        lines << QStringLiteral("Configured build: found (Debug configuration selected by the client)");
        lines << QStringLiteral("Generator: %1")
            .arg(generator.isEmpty() ? QStringLiteral("unknown") : generator);
        if (!compiler.isEmpty())
        {
            const QRegularExpression msvcPathPattern(
                QStringLiteral("(?:^|[/\\\\])MSVC[/\\\\]([^/\\\\]+)[/\\\\]"),
                QRegularExpression::CaseInsensitiveOption);
            const auto msvcMatch = msvcPathPattern.match(compiler);
            const QString compilerVersion = msvcMatch.hasMatch()
                ? QStringLiteral("; MSVC toolset %1").arg(msvcMatch.captured(1))
                : QString{};
            lines << QStringLiteral("C++ compiler: %1 (%2)")
                .arg(QDir::toNativeSeparators(compiler),
                    (QFileInfo(compiler).isFile() ? QStringLiteral("found") : QStringLiteral("missing")) +
                        compilerVersion);
        }
        else
        {
            lines << QStringLiteral("C++ compiler: not recorded in CMakeCache.txt");
        }
        if (!windowsSdkVersion.isEmpty())
        {
            lines << QStringLiteral("Windows SDK: %1").arg(windowsSdkVersion);
        }
        if (!projectQtDirectory.isEmpty())
        {
            const bool projectQtAvailable = QFileInfo(
                QDir(projectQtDirectory).filePath(QStringLiteral("Qt6Config.cmake"))).isFile();
            lines << QStringLiteral("Project Qt package: %1 (%2)")
                .arg(projectQtAvailable ? QStringLiteral("found") : QStringLiteral("missing"),
                    QDir::toNativeSeparators(projectQtDirectory));
        }
        return lines.join(QLatin1Char('\n'));
    }

    bool CMakeProjectController::IsBusy() const noexcept
    {
        return m_busy;
    }

    void CMakeProjectController::Configure()
    {
        BeginRequest(Request::Configure);
    }

    void CMakeProjectController::Build()
    {
        BeginRequest(Request::Build);
    }

    void CMakeProjectController::RefreshTests()
    {
        if (m_busy)
        {
            return;
        }

        BeginRequest(Request::DiscoverTests);
    }

    void CMakeProjectController::RunTest(
        const QString& testName)
    {
        if (testName.trimmed().isEmpty())
        {
            return;
        }

        m_pendingTestName = testName;
        BeginRequest(Request::RunTest);
    }

    void CMakeProjectController::RunAllTests(
        int maximumParallelTests)
    {
        if (m_busy)
        {
            return;
        }

        if (maximumParallelTests < MinimumRunAllTestsParallelism ||
            maximumParallelTests > MaximumRunAllTestsParallelism)
        {
            emit OutputReceived(QStringLiteral(
                "[ERROR] Maximum test parallelism must be between %1 and %2.\n")
                .arg(MinimumRunAllTestsParallelism)
                .arg(MaximumRunAllTestsParallelism));
            emit OperationFinished(QStringLiteral("Tests"), false);
            return;
        }

        m_maximumParallelTests = maximumParallelTests;
        BeginRequest(Request::RunAllTests);
    }

    QStringList CMakeProjectController::RunnableApplications() const
    {
        QStringList applications;
        const QString buildDirectory = BuildDirectory();
        if (buildDirectory.isEmpty() || !QFileInfo(buildDirectory).isDir())
        {
            return applications;
        }

        QDirIterator iterator(
            buildDirectory,
            QDir::Files | QDir::NoSymLinks,
            QDirIterator::Subdirectories);
        while (iterator.hasNext())
        {
            const QString path = QDir::cleanPath(iterator.next());
            const QFileInfo info(path);
#ifdef Q_OS_WIN
            if (info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0)
            {
                continue;
            }
#else
            if (!info.isExecutable())
            {
                continue;
            }
#endif

            const QString normalizedPath = QDir::cleanPath(info.absoluteFilePath());
            const bool isTestExecutable = std::any_of(
                m_testExecutablePaths.cbegin(),
                m_testExecutablePaths.cend(),
                [&normalizedPath](const QString& testPath)
                {
                    return QString::compare(
                        normalizedPath, testPath, Qt::CaseInsensitive) == 0;
                });
            if (isTestExecutable)
            {
                continue;
            }

            const QString relativePath = QDir(buildDirectory).relativeFilePath(path);
            const QStringList pathParts = relativePath.split(
                QLatin1Char('/'), Qt::SkipEmptyParts);
            const bool generatedTool = std::any_of(
                pathParts.cbegin(), pathParts.cend(),
                [](const QString& part)
                {
                    return part.compare(QStringLiteral("_deps"), Qt::CaseInsensitive) == 0 ||
                        part.compare(QStringLiteral("CMakeFiles"), Qt::CaseInsensitive) == 0 ||
                        part.compare(QStringLiteral("Testing"), Qt::CaseInsensitive) == 0;
                });
            if (!generatedTool)
            {
                applications.push_back(normalizedPath);
            }
        }

        std::sort(applications.begin(), applications.end(),
            [](const QString& left, const QString& right)
            {
                return QString::compare(left, right, Qt::CaseInsensitive) < 0;
            });
        applications.removeDuplicates();
        return applications;
    }

    bool CMakeProjectController::LaunchApplication(
        const QString& executablePath,
        QString& errorMessage) const
    {
        const QFileInfo executableInfo(executablePath);
        if (!executableInfo.isFile())
        {
            errorMessage = QStringLiteral("The selected application no longer exists: %1")
                .arg(QDir::toNativeSeparators(executablePath));
            return false;
        }

        const QString workingDirectory = m_projectRoot.isEmpty()
            ? executableInfo.absolutePath()
            : m_projectRoot;
        if (!QProcess::startDetached(
                executableInfo.absoluteFilePath(), {}, workingDirectory))
        {
            errorMessage = QStringLiteral("Could not start the selected application: %1")
                .arg(QDir::toNativeSeparators(executableInfo.absoluteFilePath()));
            return false;
        }
        return true;
    }

    void CMakeProjectController::BeginRequest(
        Request request)
    {
        if (m_busy)
        {
            return;
        }

        m_request = request;

        if (m_projectRoot.isEmpty())
        {
            const QString requestName = CurrentRequestName();
            m_request = Request::None;
            emit OutputReceived(QStringLiteral(
                "[ERROR] Open a project before using CMake build or test actions.\n"));
            emit OperationFinished(requestName, false);
            return;
        }

        m_busy = true;
        emit BusyChanged(true);

        if (request == Request::Configure ||
            request == Request::Build)
        {
            StartConfigure();
            return;
        }

        if (request == Request::DiscoverTests)
        {
            if (!HasConfiguredBuild())
            {
                emit TestsDiscovered({});
                FinishRequest(
                    true,
                    QStringLiteral("No configured CMake build was found. Configure CMake to discover tests."));
                return;
            }

            StartTestDiscovery();
            return;
        }

        if (request == Request::RunTest ||
            request == Request::RunAllTests)
        {
            if (!HasConfiguredBuild())
            {
                FinishRequest(
                    false,
                    QStringLiteral("Configure CMake before running tests."));
                return;
            }

            emit OutputReceived(
                QStringLiteral("[TEST] Building project targets before running tests.\n"));
            StartBuild();
        }
    }

    void CMakeProjectController::StartConfigure()
    {
        emit TestsDiscovered({});

        const QString cmakeLists = QDir(m_projectRoot).filePath(
            QStringLiteral("CMakeLists.txt"));
        if (!QFileInfo::exists(cmakeLists))
        {
            emit TestsDiscovered({});
            FinishRequest(
                false,
                QStringLiteral("No CMakeLists.txt exists at the project root: %1")
                    .arg(QDir::toNativeSeparators(m_projectRoot)));
            return;
        }

        const QString cmake = CMakeExecutable();
        if (cmake.isEmpty())
        {
            FinishRequest(
                false,
                QStringLiteral("CMake was not found on PATH."));
            return;
        }

        emit OutputReceived(
            QStringLiteral("[CMAKE] Configure/check: %1\n")
                .arg(QDir::toNativeSeparators(m_projectRoot)));

        QStringList configureArguments{
            QStringLiteral("-S"), m_projectRoot,
            QStringLiteral("-B"), BuildDirectory(),
            QStringLiteral("-DCMAKE_BUILD_TYPE=Debug")
        };

        QSettings settings(
            QSettings::IniFormat,
            QSettings::UserScope,
            QStringLiteral("BootstrapForge"),
            QStringLiteral("BootstrapForge.Client"));
        QString qt6CMakeDirectory = settings.value(
            QStringLiteral("tools/qt6CMakeDirectory")).toString().trimmed();
        if (qt6CMakeDirectory.isEmpty())
        {
            qt6CMakeDirectory = CompiledQt6CMakeDirectory();
        }
        qt6CMakeDirectory = QDir::fromNativeSeparators(qt6CMakeDirectory);
        if (!qt6CMakeDirectory.isEmpty() &&
            QFileInfo::exists(QDir(qt6CMakeDirectory).filePath(
                QStringLiteral("Qt6Config.cmake"))))
        {
            configureArguments.push_back(
                QStringLiteral("-DQt6_DIR=%1").arg(qt6CMakeDirectory));
        }

        StartProcess(
            Phase::Configure,
            cmake,
            configureArguments);
    }

    void CMakeProjectController::StartBuild()
    {
        const QString cmake = CMakeExecutable();
        if (cmake.isEmpty())
        {
            FinishRequest(
                false,
                QStringLiteral("CMake was not found on PATH."));
            return;
        }

        emit OutputReceived(QStringLiteral("[BUILD] Building Debug configuration.\n"));
        StartProcess(
            Phase::Build,
            cmake,
            {
                QStringLiteral("--build"), BuildDirectory(),
                QStringLiteral("--config"), QStringLiteral("Debug")
            });
    }

    void CMakeProjectController::StartTestDiscovery()
    {
        const QString ctest = CTestExecutable();
        if (ctest.isEmpty())
        {
            const bool configureOrBuildSucceeded =
                m_request == Request::Configure ||
                m_request == Request::Build;
            emit OutputReceived(
                QStringLiteral("[WARN] CTest was not found beside CMake or on PATH; test discovery was skipped.\n"));
            FinishRequest(
                configureOrBuildSucceeded,
                QStringLiteral("CTest was not found beside CMake or on PATH."));
            return;
        }

        emit OutputReceived(QStringLiteral("[TEST] Discovering CTest tests.\n"));
        StartProcess(
            Phase::DiscoverTests,
            ctest,
            {
                QStringLiteral("--test-dir"), BuildDirectory(),
                QStringLiteral("--show-only=json-v1"),
                QStringLiteral("--build-config"), QStringLiteral("Debug")
            });
    }

    void CMakeProjectController::StartTestRun(
        bool runAll)
    {
        const QString ctest = CTestExecutable();
        if (ctest.isEmpty())
        {
            FinishRequest(
                false,
                QStringLiteral("CTest was not found beside CMake or on PATH."));
            return;
        }

        const QStringList arguments = Detail::MakeCTestRunArguments(
            BuildDirectory(),
            runAll,
            m_pendingTestName,
            m_maximumParallelTests);

        emit OutputReceived(
            runAll
                ? QStringLiteral("[TEST] Running all registered tests (maximum concurrency: %1).\n")
                    .arg(m_maximumParallelTests)
                : QStringLiteral("[TEST] Running %1.\n").arg(m_pendingTestName));

        StartProcess(
            Phase::RunTests,
            ctest,
            arguments);
    }

    void CMakeProjectController::StartProcess(
        Phase phase,
        const QString& program,
        const QStringList& arguments)
    {
        m_phase = phase;
        m_standardOutput.clear();
        m_process->setWorkingDirectory(m_projectRoot);
        m_process->setProgram(program);
        m_process->setArguments(arguments);
        m_process->start();
    }

    void CMakeProjectController::ConsumeProcessOutput()
    {
        const QByteArray standardOutput =
            m_process->readAllStandardOutput();
        const QByteArray standardError =
            m_process->readAllStandardError();

        const QString outputText = QString::fromLocal8Bit(standardOutput);
        const QString errorText = QString::fromLocal8Bit(standardError);
        m_standardOutput += outputText;

        if (!outputText.isEmpty() && m_phase != Phase::DiscoverTests)
        {
            emit OutputReceived(outputText);
        }
        if (!errorText.isEmpty())
        {
            emit OutputReceived(errorText);
        }
    }

    void CMakeProjectController::OnProcessFinished(
        int exitCode,
        int exitStatus)
    {
        if (m_phase == Phase::Idle)
        {
            return;
        }

        ConsumeProcessOutput();

        const bool succeeded =
            exitStatus == static_cast<int>(QProcess::NormalExit) &&
            exitCode == 0;
        if (!succeeded)
        {
            if (m_phase == Phase::DiscoverTests &&
                (m_request == Request::Configure ||
                    m_request == Request::Build))
            {
                emit TestsDiscovered({});
                emit OutputReceived(
                    QStringLiteral("[WARN] CMake completed, but CTest test discovery failed.\n"));
                FinishRequest(
                    true,
                    QStringLiteral("CMake operation completed; test discovery failed with exit code %1.")
                        .arg(exitCode));
                return;
            }

            FinishRequest(
                false,
                QStringLiteral("%1 failed with exit code %2.")
                    .arg(CurrentRequestName())
                    .arg(exitCode));
            return;
        }

        if (m_phase == Phase::Configure)
        {
            emit OutputReceived(QStringLiteral("[CMAKE] Configuration completed.\n"));
            if (m_request == Request::Build)
            {
                StartBuild();
                return;
            }
            StartTestDiscovery();
            return;
        }

        if (m_phase == Phase::Build)
        {
            emit OutputReceived(QStringLiteral("[BUILD] Build completed.\n"));
            if (m_request == Request::RunTest ||
                m_request == Request::RunAllTests)
            {
                StartTestDiscovery();
                return;
            }
            StartTestDiscovery();
            return;
        }

        if (m_phase == Phase::DiscoverTests)
        {
            const QJsonDocument document = QJsonDocument::fromJson(
                m_standardOutput.toUtf8());
            if (!document.isObject())
            {
                emit TestsDiscovered({});
                const bool configureOrBuildSucceeded =
                    m_request == Request::Configure ||
                    m_request == Request::Build;
                if (configureOrBuildSucceeded)
                {
                    emit OutputReceived(
                        QStringLiteral("[WARN] CMake completed, but CTest returned invalid discovery JSON.\n"));
                }
                FinishRequest(
                    configureOrBuildSucceeded,
                    QStringLiteral("CTest returned invalid test-discovery JSON."));
                return;
            }

            QStringList testNames;
            m_testExecutablePaths.clear();
            m_discoveredTestNames.clear();
            m_testExecutablesByName.clear();
            const QJsonArray tests = document.object()
                .value(QStringLiteral("tests")).toArray();
            for (const QJsonValue& value : tests)
            {
                const QJsonObject testObject = value.toObject();
                const QString testName = testObject
                    .value(QStringLiteral("name")).toString();
                if (!testName.isEmpty())
                {
                    testNames.push_back(testName);
                }

                const QJsonArray command = testObject
                    .value(QStringLiteral("command")).toArray();
                QStringList executablePaths;
                if (!command.isEmpty())
                {
                    const QString commandName = command.at(0).toString();
                    QString executablePath;
                    if (QFileInfo(commandName).isAbsolute())
                    {
                        executablePath = commandName;
                    }
                    else if (commandName.contains(QLatin1Char('/')) ||
                        commandName.contains(QLatin1Char('\\')))
                    {
                        executablePath = QDir(BuildDirectory()).absoluteFilePath(commandName);
                    }
                    else
                    {
                        executablePath = QStandardPaths::findExecutable(commandName);
                        if (executablePath.isEmpty())
                        {
                            executablePath = QDir(BuildDirectory()).absoluteFilePath(commandName);
                        }
                    }
                    executablePath = QDir::cleanPath(QFileInfo(executablePath).absoluteFilePath());
                    executablePaths.push_back(executablePath);
                    m_testExecutablePaths.push_back(executablePath);
                }
                if (!testName.isEmpty())
                {
                    m_testExecutablesByName.insert(testName, executablePaths);
                }
            }

            m_discoveredTestNames = testNames;
            emit TestsDiscovered(testNames);
            emit OutputReceived(
                QStringLiteral("[TEST] Discovered %1 registered test(s).\n")
                    .arg(testNames.size()));
            if (m_request == Request::RunTest || m_request == Request::RunAllTests)
            {
                QString validationError;
                if (!ValidateDiscoveredTestsForRun(validationError))
                {
                    FinishRequest(false, validationError);
                    return;
                }
                StartTestRun(m_request == Request::RunAllTests);
                return;
            }
            FinishRequest(
                true,
                QStringLiteral("Discovered %1 registered test(s).")
                    .arg(testNames.size()));
            return;
        }

        if (m_phase == Phase::RunTests)
        {
            FinishRequest(
                true,
                QStringLiteral("CTest completed successfully."));
        }
    }

    bool CMakeProjectController::ValidateDiscoveredTestsForRun(
        QString& errorMessage) const
    {
        if (m_discoveredTestNames.isEmpty())
        {
            errorMessage = QStringLiteral(
                "No CTest tests are registered after the build; no test command was run.");
            return false;
        }

        QStringList selectedTests;
        if (m_request == Request::RunAllTests)
        {
            selectedTests = m_discoveredTestNames;
        }
        else
        {
            if (!m_discoveredTestNames.contains(m_pendingTestName, Qt::CaseSensitive))
            {
                errorMessage = QStringLiteral(
                    "The selected test is no longer registered after the build: %1")
                    .arg(m_pendingTestName);
                return false;
            }
            selectedTests.push_back(m_pendingTestName);
        }

        QStringList missing;
        for (const QString& testName : selectedTests)
        {
            const QStringList executables = m_testExecutablesByName.value(testName);
            if (executables.isEmpty())
            {
                missing.push_back(QStringLiteral("%1 (CTest command is empty)").arg(testName));
                continue;
            }
            for (const QString& executable : executables)
            {
                if (!QFileInfo(executable).isFile())
                {
                    missing.push_back(QStringLiteral("%1: %2")
                        .arg(testName, QDir::toNativeSeparators(executable)));
                }
            }
        }
        if (!missing.isEmpty())
        {
            errorMessage = QStringLiteral(
                "Test executable(s) are missing after the build; CTest was not started:\n%1")
                .arg(missing.join(QLatin1Char('\n')));
            return false;
        }
        return true;
    }

    void CMakeProjectController::OnProcessError()
    {
        if (m_phase == Phase::Idle)
        {
            return;
        }

        if (m_phase == Phase::DiscoverTests &&
            (m_request == Request::Configure ||
                m_request == Request::Build))
        {
            emit TestsDiscovered({});
            emit OutputReceived(
                QStringLiteral("[WARN] CMake completed, but CTest could not start for test discovery.\n"));
            FinishRequest(
                true,
                QStringLiteral("CMake operation completed; test discovery could not start: %1")
                    .arg(m_process->errorString()));
            return;
        }

        FinishRequest(
            false,
            QStringLiteral("Could not start %1: %2")
                .arg(CurrentRequestName(), m_process->errorString()));
    }

    void CMakeProjectController::FinishRequest(
        bool succeeded,
        const QString& summary)
    {
        const QString requestName = CurrentRequestName();
        m_phase = Phase::Idle;
        m_request = Request::None;
        m_pendingTestName.clear();

        emit OutputReceived(
            QStringLiteral("[%1] %2\n")
                .arg(succeeded ? QStringLiteral("OK") : QStringLiteral("ERROR"), summary));

        m_busy = false;
        emit BusyChanged(false);
        emit OperationFinished(requestName, succeeded);
    }

    QString CMakeProjectController::CMakeExecutable() const
    {
        QSettings settings(
            QSettings::IniFormat,
            QSettings::UserScope,
            QStringLiteral("BootstrapForge"),
            QStringLiteral("BootstrapForge.Client"));
        const QString configured = settings.value(
            QStringLiteral("tools/cmakeExecutable")).toString();
        if (!configured.isEmpty() && QFileInfo(configured).isFile())
        {
            return configured;
        }

        QString executable = QStandardPaths::findExecutable(QStringLiteral("cmake"));
        if (executable.isEmpty())
        {
            executable = QStandardPaths::findExecutable(QStringLiteral("cmake.exe"));
        }
        if (!executable.isEmpty())
        {
            return executable;
        }

#ifdef Q_OS_WIN
        const QString programFiles = qEnvironmentVariable("ProgramFiles");
        const QString programFilesX86 = qEnvironmentVariable("ProgramFiles(x86)");
        const QStringList editions{
            QStringLiteral("Community"),
            QStringLiteral("Professional"),
            QStringLiteral("Enterprise"),
            QStringLiteral("BuildTools")};
        for (const QString& root : {programFiles, programFilesX86})
        {
            if (root.isEmpty())
            {
                continue;
            }

            const QString standalone = QDir(root).filePath(
                QStringLiteral("CMake/bin/cmake.exe"));
            if (QFileInfo(standalone).isFile())
            {
                return standalone;
            }

            for (const QString& edition : editions)
            {
                const QString candidate = QDir(root).filePath(
                    QStringLiteral("Microsoft Visual Studio/2022/%1/Common7/IDE/"
                        "CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe")
                        .arg(edition));
                if (QFileInfo(candidate).isFile())
                {
                    return candidate;
                }
            }
        }
#endif
        return {};
    }

    QString CMakeProjectController::CTestExecutable() const
    {
        const QString cmake = CMakeExecutable();
        if (!cmake.isEmpty())
        {
            const QString executable = QDir(QFileInfo(cmake).absolutePath())
                .filePath(QStringLiteral("ctest.exe"));
            if (QFileInfo::exists(executable))
            {
                return executable;
            }

            const QString extensionlessExecutable = QDir(QFileInfo(cmake).absolutePath())
                .filePath(QStringLiteral("ctest"));
            if (QFileInfo::exists(extensionlessExecutable))
            {
                return extensionlessExecutable;
            }
        }

        return QStandardPaths::findExecutable(QStringLiteral("ctest"));
    }

    QString CMakeProjectController::CurrentRequestName() const
    {
        switch (m_request)
        {
        case Request::Configure:
            return QStringLiteral("CMake check");
        case Request::Build:
            return QStringLiteral("Build");
        case Request::DiscoverTests:
            return QStringLiteral("Test discovery");
        case Request::RunTest:
        case Request::RunAllTests:
            return m_phase == Phase::Build
                ? QStringLiteral("Test build")
                : QStringLiteral("Tests");
        case Request::None:
        default:
            return QStringLiteral("CMake operation");
        }
    }

    bool CMakeProjectController::HasConfiguredBuild() const
    {
        return QFileInfo::exists(
            QDir(BuildDirectory()).filePath(QStringLiteral("CMakeCache.txt")));
    }

} // namespace BootstrapForge::Client::Build
