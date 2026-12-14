#include <BootstrapForge/Client/Build/BundledCliResolver.hpp>
#include <BootstrapForge/Client/Build/CMakeProjectController.hpp>
#include <BootstrapForge/Client/Build/CTestRunArguments.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <iostream>

namespace
{
    int Fail(const char* message)
    {
        std::cerr << message << '\n';
        return 1;
    }

    int RunFakeCMake(const QStringList& arguments)
    {
        if (arguments.contains(QStringLiteral("--build")))
        {
            QThread::msleep(250);
            return 0;
        }

        std::cerr << "Unexpected fake CMake invocation.\n";
        return 2;
    }

    int RunFakeCTest(const QStringList& arguments)
    {
        if (arguments.contains(QStringLiteral("--show-only=json-v1")))
        {
            QJsonArray command;
            command.append(QCoreApplication::applicationFilePath());

            QJsonObject test;
            test.insert(QStringLiteral("name"), QStringLiteral("fixture.test"));
            test.insert(QStringLiteral("command"), command);

            QJsonArray tests;
            tests.append(test);
            QJsonObject root;
            root.insert(QStringLiteral("tests"), tests);

            const QByteArray output = QJsonDocument(root).toJson(QJsonDocument::Compact);
            std::fwrite(output.constData(), 1, static_cast<size_t>(output.size()), stdout);
            std::fflush(stdout);
            return 0;
        }

        const QByteArray capturePath =
            qgetenv("BOOTSTRAPFORGE_TEST_CTEST_CAPTURE");
        QFile capture(QString::fromLocal8Bit(capturePath));
        if (capturePath.isEmpty() || !capture.open(QIODevice::WriteOnly))
        {
            std::cerr << "Could not write the captured CTest invocation.\n";
            return 3;
        }

        QJsonArray argumentsJson;
        for (int index = 1; index < arguments.size(); ++index)
        {
            argumentsJson.append(arguments.at(index));
        }
        capture.write(QJsonDocument(argumentsJson).toJson(QJsonDocument::Compact));
        return 0;
    }

    bool WriteFixtureFile(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write("fixture") == 7;
    }

    int RunBundledCliResolverTests()
    {
        using BootstrapForge::Client::Build::ResolveBundledCliExecutable;

        QTemporaryDir temporary;
        if (!temporary.isValid())
        {
            return Fail("Could not create the CLI resolver fixture root.");
        }

        const QString stagedRoot = QDir(temporary.path()).filePath(
            QStringLiteral("staged"));
        const QString stagedClientDir = QDir(stagedRoot).filePath(
            QStringLiteral("client-package/Release"));
        const QString stagedCliDir = QDir(stagedRoot).filePath(
            QStringLiteral("bin/Release"));
        const QString stagedOtherCliDir = QDir(stagedRoot).filePath(
            QStringLiteral("bin/Debug"));
        if (!QDir().mkpath(stagedClientDir) ||
            !QDir().mkpath(stagedCliDir) ||
            !QDir().mkpath(stagedOtherCliDir))
        {
            return Fail("Could not create the staged CLI resolver layout.");
        }
        const QString stagedClient = QDir(stagedClientDir).filePath(
            QStringLiteral("BootstrapForge.Client.exe"));
        const QString stagedCli = QDir(stagedCliDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        const QString stagedWrongConfiguration = QDir(stagedOtherCliDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        const QString stagedStaleBesideClient = QDir(stagedClientDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        if (!WriteFixtureFile(stagedClient) ||
            !WriteFixtureFile(stagedCli) ||
            !WriteFixtureFile(stagedWrongConfiguration) ||
            !WriteFixtureFile(stagedStaleBesideClient))
        {
            return Fail("Could not create the staged CLI resolver files.");
        }

        const auto stagedResolution = ResolveBundledCliExecutable(stagedClientDir);
        if (!stagedResolution ||
            QDir::cleanPath(*stagedResolution) != QDir::cleanPath(stagedCli))
        {
            return Fail("A staged Release client must use its matching package bin CLI, not the stale adjacent or Debug CLI.");
        }

        const QString buildRoot = QDir(temporary.path()).filePath(
            QStringLiteral("build"));
        const QString buildClientDir = QDir(buildRoot).filePath(
            QStringLiteral("client-package/Debug"));
        const QString buildReleaseCliDir = QDir(buildRoot).filePath(
            QStringLiteral("bin/Release"));
        const QString buildDebugCliDir = QDir(buildRoot).filePath(
            QStringLiteral("bin/Debug"));
        const QString sourceCliDir = QDir(temporary.path()).filePath(
            QStringLiteral("source/bin/Debug"));
        if (!QDir().mkpath(buildClientDir) ||
            !QDir().mkpath(buildReleaseCliDir) ||
            !QDir().mkpath(sourceCliDir))
        {
            return Fail("Could not create the normal build CLI resolver layout.");
        }
        const QString buildClient = QDir(buildClientDir).filePath(
            QStringLiteral("BootstrapForge.Client.exe"));
        const QString buildWrongConfiguration = QDir(buildReleaseCliDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        const QString staleSourceCli = QDir(sourceCliDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        const QString staleAdjacentCli = QDir(buildClientDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        if (!WriteFixtureFile(buildClient) ||
            !WriteFixtureFile(buildWrongConfiguration) ||
            !WriteFixtureFile(staleSourceCli) ||
            !WriteFixtureFile(staleAdjacentCli))
        {
            return Fail("Could not create stale/mismatched normal-build CLI fixtures.");
        }

        if (ResolveBundledCliExecutable(buildClientDir))
        {
            return Fail("A Debug client must not fall back to a stale adjacent, source-bin, or Release CLI.");
        }

        if (!QDir().mkpath(buildDebugCliDir))
        {
            return Fail("Could not create the matching Debug CLI directory.");
        }
        const QString buildCli = QDir(buildDebugCliDir).filePath(
            QStringLiteral("BootstrapForgeCLI.exe"));
        if (!WriteFixtureFile(buildCli))
        {
            return Fail("Could not create the matching normal-build CLI.");
        }
        const auto buildResolution = ResolveBundledCliExecutable(buildClientDir);
        if (!buildResolution ||
            QDir::cleanPath(*buildResolution) != QDir::cleanPath(buildCli))
        {
            return Fail("A normal Debug build must use its matching build-tree bin CLI.");
        }

        const QString invalidRoot = QDir(temporary.path()).filePath(
            QStringLiteral("moved"));
        const QString invalidClientDir = QDir(invalidRoot).filePath(
            QStringLiteral("Debug"));
        if (!QDir().mkpath(invalidClientDir) ||
            !WriteFixtureFile(QDir(invalidClientDir).filePath(
                QStringLiteral("BootstrapForge.Client.exe"))) ||
            !WriteFixtureFile(QDir(invalidRoot).filePath(
                QStringLiteral("BootstrapForgeCLI.exe"))))
        {
            return Fail("Could not create the invalid-layout CLI fixture.");
        }
        if (ResolveBundledCliExecutable(invalidClientDir))
        {
            return Fail("CLI resolution must reject an unexpected GUI directory layout.");
        }

        return 0;
    }

    int RunArgumentTests()
    {
        using BootstrapForge::Client::Build::Detail::MakeCTestRunArguments;
        using BootstrapForge::Client::Build::MaximumRunAllTestsParallelism;
        using BootstrapForge::Client::Build::MinimumRunAllTestsParallelism;

        static_assert(MinimumRunAllTestsParallelism == 1);
        static_assert(MaximumRunAllTestsParallelism == 256);

        const QString buildDirectory = QStringLiteral("C:/project/build");
        const QStringList parallel = MakeCTestRunArguments(
            buildDirectory, true, {}, 4);
        const QStringList expectedParallel{
            QStringLiteral("--test-dir"), buildDirectory,
            QStringLiteral("--build-config"), QStringLiteral("Debug"),
            QStringLiteral("--output-on-failure"),
            QStringLiteral("--parallel"), QStringLiteral("4")
        };
        if (parallel != expectedParallel)
        {
            return Fail("Run All Tests must pass the selected cap to CTest.");
        }

        const QStringList serial = MakeCTestRunArguments(
            buildDirectory, true, {}, 1);
        const QStringList expectedSerial{
            QStringLiteral("--test-dir"), buildDirectory,
            QStringLiteral("--build-config"), QStringLiteral("Debug"),
            QStringLiteral("--output-on-failure"),
            QStringLiteral("--parallel"), QStringLiteral("1")
        };
        if (serial != expectedSerial)
        {
            return Fail("A serial Run All Tests request must cap CTest at one concurrent test.");
        }

        const QString selectedName = QStringLiteral("suite [smoke]");
        const QStringList single = MakeCTestRunArguments(
            buildDirectory, false, selectedName, 8);
        if (single.contains(QStringLiteral("--parallel")))
        {
            return Fail("Run One Test must not apply the Run All Tests parallelism choice.");
        }

        const int selectorIndex = single.indexOf(QStringLiteral("--tests-regex"));
        if (selectorIndex < 0 || selectorIndex + 1 >= single.size())
        {
            return Fail("Run One Test must keep its exact-name selector.");
        }
        const QRegularExpression selector(single.at(selectorIndex + 1));
        if (!selector.match(selectedName).hasMatch() ||
            selector.match(QStringLiteral("suite smoke")).hasMatch())
        {
            return Fail("Run One Test must escape regex characters in test names.");
        }

        return 0;
    }

    int RunControllerTests()
    {
        using BootstrapForge::Client::Build::CMakeProjectController;
        using BootstrapForge::Client::Build::MaximumRunAllTestsParallelism;

        QTemporaryDir temporary;
        if (!temporary.isValid())
        {
            Fail("Could not create a temporary controller-test directory.");
            return 1;
        }

        const QString projectRoot = QDir(temporary.path()).filePath(
            QStringLiteral("project"));
        const QString buildDirectory = QDir(projectRoot).filePath(
            QStringLiteral(".bootstrapforge/build"));
        const QString fakeToolsDirectory = QDir(temporary.path()).filePath(
            QStringLiteral("fake-tools"));
        if (!QDir().mkpath(buildDirectory) ||
            !QDir().mkpath(fakeToolsDirectory))
        {
            Fail("Could not create the temporary project fixture.");
            return 1;
        }

        QFile cmakeLists(QDir(projectRoot).filePath(QStringLiteral("CMakeLists.txt")));
        QFile cache(QDir(buildDirectory).filePath(QStringLiteral("CMakeCache.txt")));
        if (!cmakeLists.open(QIODevice::WriteOnly | QIODevice::Text) ||
            !cache.open(QIODevice::WriteOnly | QIODevice::Text))
        {
            Fail("Could not create the temporary configured-project fixture.");
            return 1;
        }
        cmakeLists.write("cmake_minimum_required(VERSION 3.28)\nproject(Fixture NONE)\n");
        cache.write("CMAKE_GENERATOR:INTERNAL=Fixture\n");
        cmakeLists.close();
        cache.close();

#ifdef Q_OS_WIN
        const QString executableSuffix = QStringLiteral(".exe");
#else
        const QString executableSuffix;
#endif
        const QString fakeCMake = QDir(fakeToolsDirectory).filePath(
            QStringLiteral("cmake") + executableSuffix);
        const QString fakeCTest = QDir(fakeToolsDirectory).filePath(
            QStringLiteral("ctest") + executableSuffix);
        const QString runningExecutable = QCoreApplication::applicationFilePath();
        if (!QFile::copy(runningExecutable, fakeCMake) ||
            !QFile::copy(runningExecutable, fakeCTest))
        {
            Fail("Could not prepare fake CMake and CTest executables.");
            return 1;
        }
#ifndef Q_OS_WIN
        constexpr QFileDevice::Permissions executablePermissions =
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
            QFileDevice::ReadGroup | QFileDevice::ExeGroup |
            QFileDevice::ReadOther | QFileDevice::ExeOther;
        QFile::setPermissions(fakeCMake, executablePermissions);
        QFile::setPermissions(fakeCTest, executablePermissions);
#endif

        const QString settingsDirectory = QDir(temporary.path()).filePath(
            QStringLiteral("settings"));
        QSettings::setPath(
            QSettings::IniFormat, QSettings::UserScope, settingsDirectory);
        QSettings settings(
            QSettings::IniFormat,
            QSettings::UserScope,
            QStringLiteral("BootstrapForge"),
            QStringLiteral("BootstrapForge.Client"));
        settings.setValue(QStringLiteral("tools/cmakeExecutable"), fakeCMake);
        settings.remove(QStringLiteral("tools/qt6CMakeDirectory"));
        settings.sync();
        if (settings.status() != QSettings::NoError)
        {
            Fail("Could not configure the controller test's fake CMake path.");
            return 1;
        }

        const QString capturedArgumentsPath = QDir(temporary.path()).filePath(
            QStringLiteral("ctest-arguments.json"));
        qputenv(
            "BOOTSTRAPFORGE_TEST_CTEST_CAPTURE",
            QFile::encodeName(capturedArgumentsPath));

        CMakeProjectController controller;
        controller.SetProjectRoot(projectRoot);
        if (controller.ProjectRoot().isEmpty())
        {
            Fail("The controller did not accept the temporary project root.");
            return 1;
        }

        const QString readinessReport = controller.ToolchainReadinessReport();
        const QString expectedQtDirectory = QStringLiteral(
            "C:\\Qt 6 SDKs\\6.11.2\\msvc2022_64\\lib\\cmake\\Qt6");
        if (!readinessReport.contains(expectedQtDirectory))
        {
            Fail("The compiled Qt directory must preserve spaces and Windows backslashes.");
            return 1;
        }

        int operationFinishedCount = 0;
        bool lastOperationSucceeded = false;
        QString lastOperationName;
        QEventLoop eventLoop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(
            &controller,
            &CMakeProjectController::OperationFinished,
            &eventLoop,
            [&](const QString& operation, bool succeeded)
            {
                ++operationFinishedCount;
                lastOperationName = operation;
                lastOperationSucceeded = succeeded;
                if (eventLoop.isRunning())
                {
                    eventLoop.quit();
                }
            });
        QObject::connect(
            &timeout, &QTimer::timeout, &eventLoop, &QEventLoop::quit);

        timeout.start(15000);
        controller.RunAllTests(MaximumRunAllTestsParallelism);
        if (!controller.IsBusy())
        {
            Fail("The controller did not start the initial Run All Tests request.");
            return 1;
        }

        // This request must be ignored without changing the active run's cap.
        controller.RunAllTests(8);
        if (operationFinishedCount == 0)
        {
            eventLoop.exec();
        }
        timeout.stop();
        if (operationFinishedCount != 1 || !lastOperationSucceeded ||
            lastOperationName != QStringLiteral("Tests") || controller.IsBusy())
        {
            Fail("The active Run All Tests request did not finish successfully.");
            return 1;
        }

        QFile capture(capturedArgumentsPath);
        if (!capture.open(QIODevice::ReadOnly))
        {
            Fail("The fake CTest executable did not capture a test invocation.");
            return 1;
        }
        const QByteArray originalCapture = capture.readAll();
        const QJsonDocument capturedDocument = QJsonDocument::fromJson(originalCapture);
        if (!capturedDocument.isArray())
        {
            Fail("The captured CTest arguments were not valid JSON.");
            return 1;
        }
        const QJsonArray capturedArguments = capturedDocument.array();
        int parallelIndex = -1;
        for (int index = 0; index < capturedArguments.size(); ++index)
        {
            if (capturedArguments.at(index).toString() ==
                QStringLiteral("--parallel"))
            {
                parallelIndex = index;
                break;
            }
        }
        if (parallelIndex < 0 || parallelIndex + 1 >= capturedArguments.size() ||
            capturedArguments.at(parallelIndex + 1).toString() !=
                QString::number(MaximumRunAllTestsParallelism))
        {
            Fail("A busy Run All Tests request changed the active CTest parallelism cap.");
            return 1;
        }

        const auto expectRejected = [&](int invalidParallelism)
        {
            const int previousFinishCount = operationFinishedCount;
            controller.RunAllTests(invalidParallelism);
            if (controller.IsBusy() ||
                operationFinishedCount != previousFinishCount + 1 ||
                lastOperationSucceeded)
            {
                return false;
            }

            QFile unchangedCapture(capturedArgumentsPath);
            return unchangedCapture.open(QIODevice::ReadOnly) &&
                unchangedCapture.readAll() == originalCapture;
        };
        if (!expectRejected(0))
        {
            Fail("The controller must reject parallelism below 1 without starting CTest.");
            return 1;
        }
        if (!expectRejected(MaximumRunAllTestsParallelism + 1))
        {
            Fail("The controller must reject parallelism above 256 without starting CTest.");
            return 1;
        }

        qunsetenv("BOOTSTRAPFORGE_TEST_CTEST_CAPTURE");
        return 0;
    }
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    const QString executableName = QFileInfo(
        QCoreApplication::applicationFilePath()).baseName().toLower();
    const QStringList arguments = QCoreApplication::arguments();

    if (executableName == QStringLiteral("cmake"))
    {
        return RunFakeCMake(arguments);
    }
    if (executableName == QStringLiteral("ctest"))
    {
        return RunFakeCTest(arguments);
    }

    const int resolverResult = RunBundledCliResolverTests();
    if (resolverResult != 0)
    {
        return resolverResult;
    }
    const int argumentResult = RunArgumentTests();
    if (argumentResult != 0)
    {
        return argumentResult;
    }
    return RunControllerTests();
}
