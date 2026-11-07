#include <BootstrapForge/Client/Generation/GenerateDialog.hpp>

#include <BootstrapForge/Architecture/Diagnostics/DiagnosticEngine.hpp>
#include <BootstrapForge/Architecture/Grammar/Grammar.hpp>
#include <BootstrapForge/Architecture/Parsing/GenerateCommandParser.hpp>
#include <BootstrapForge/Application/Generation/GenerationPlanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/CodePackageLoader.hpp>

#include <QAbstractItemView>
#include <QComboBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QSplitter>
#include <QStackedWidget>
#include <QStringList>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVariant>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <string>
#include <utility>

namespace BootstrapForge::Client::Generation
{
    namespace
    {
        void FitDialogToAvailableScreen(QDialog& dialog, QSize preferredSize)
        {
            const QScreen* targetScreen = dialog.screen();
            if (targetScreen == nullptr)
            {
                targetScreen = QGuiApplication::primaryScreen();
            }
            if (targetScreen == nullptr)
            {
                dialog.resize(preferredSize);
                return;
            }

            const QSize availableSize = targetScreen->availableGeometry().size();
            const QSize maximumSize(
                std::max(1, availableSize.width() - 32),
                std::max(1, availableSize.height() - 48));
            const QSize fittedSize(
                std::min(preferredSize.width(), maximumSize.width()),
                std::min(preferredSize.height(), maximumSize.height()));

            dialog.setMinimumSize(
                std::min(480, fittedSize.width()),
                std::min(320, fittedSize.height()));
            dialog.resize(fittedSize);
        }

        std::filesystem::path ToFilesystemPath(const QString& value)
        {
#ifdef _WIN32
            return std::filesystem::path(value.toStdWString());
#else
            const QByteArray utf8 = value.toUtf8();
            const auto* begin = reinterpret_cast<const char8_t*>(utf8.constData());
            return std::filesystem::path(
                std::u8string(begin, static_cast<std::size_t>(utf8.size())));
#endif
        }

        QString ToQString(const std::filesystem::path& value)
        {
#ifdef _WIN32
            return QString::fromStdWString(value.wstring());
#else
            const auto utf8 = value.generic_u8string();
            return QString::fromUtf8(
                reinterpret_cast<const char*>(utf8.data()),
                static_cast<qsizetype>(utf8.size()));
#endif
        }

        QString KindText(Application::Generation::GenerationEntryKind kind)
        {
            switch (kind)
            {
            case Application::Generation::GenerationEntryKind::Directory:
                return QStringLiteral("Directory");
            case Application::Generation::GenerationEntryKind::File:
                return QStringLiteral("Add / create file");
            case Application::Generation::GenerationEntryKind::RemoveFile:
                return QStringLiteral("Remove file");
            }
            return QStringLiteral("Unknown");
        }

        QString NormalizePlanPath(QString path)
        {
            path.replace(QLatin1Char('\\'), QLatin1Char('/'));
            while (path.startsWith(QStringLiteral("./")))
            {
                path.remove(0, 2);
            }
            return path;
        }

        Infrastructure::Generation::RemovalDecision PreviewRemoval(
            QWidget* parent,
            const std::filesystem::path& relativePath,
            const std::string& existing)
        {
            QDialog dialog(parent);
            dialog.setWindowTitle(QStringLiteral("Confirm file removal"));
            FitDialogToAvailableScreen(dialog, QSize(900, 650));

            auto* layout = new QVBoxLayout(&dialog);
            auto* heading = new QLabel(
                QStringLiteral("Review the existing file before removing it:\n%1")
                    .arg(ToQString(relativePath)),
                &dialog);
            heading->setWordWrap(true);
            layout->addWidget(heading);

            auto* editor = new QPlainTextEdit(&dialog);
            editor->setReadOnly(true);
            editor->setLineWrapMode(QPlainTextEdit::NoWrap);
            editor->setPlainText(QString::fromUtf8(
                existing.data(), static_cast<qsizetype>(existing.size())));
            editor->setPlaceholderText(QStringLiteral("(empty file)"));
            QFont font = editor->font();
            font.setStyleHint(QFont::Monospace);
            editor->setFont(font);
            layout->addWidget(editor, 1);

            auto* buttons = new QDialogButtonBox(&dialog);
            auto* remove = buttons->addButton(
                QStringLiteral("Remove this file"), QDialogButtonBox::DestructiveRole);
            auto* keep = buttons->addButton(
                QStringLiteral("Keep file / skip"), QDialogButtonBox::ActionRole);
            auto* stop = buttons->addButton(
                QStringLiteral("Stop plan"), QDialogButtonBox::RejectRole);
            layout->addWidget(buttons);

            Infrastructure::Generation::RemovalDecision decision =
                Infrastructure::Generation::RemovalDecision::Stop;
            QObject::connect(remove, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::RemovalDecision::Delete;
                dialog.accept();
            });
            QObject::connect(keep, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::RemovalDecision::Skip;
                dialog.accept();
            });
            QObject::connect(stop, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::RemovalDecision::Stop;
                dialog.reject();
            });
            dialog.exec();
            return decision;
        }

        bool IsSafePathSegment(const QString& segment)
        {
            if (segment.isEmpty() || segment == QStringLiteral(".") ||
                segment == QStringLiteral("..") ||
                segment.endsWith(QLatin1Char('.')) ||
                segment.endsWith(QLatin1Char(' ')))
            {
                return false;
            }

            const QString forbidden = QStringLiteral("<>:\"/\\|?*");
            for (const QChar character : segment)
            {
                if (character.unicode() < 32 || forbidden.contains(character))
                {
                    return false;
                }
            }

            const QString deviceName = segment.section(QLatin1Char('.'), 0, 0)
                .toUpper();
            return deviceName != QStringLiteral("CON") &&
                deviceName != QStringLiteral("PRN") &&
                deviceName != QStringLiteral("AUX") &&
                deviceName != QStringLiteral("NUL") &&
                !(deviceName.size() == 4 &&
                    (deviceName.startsWith(QStringLiteral("COM")) ||
                        deviceName.startsWith(QStringLiteral("LPT"))) &&
                    deviceName.back() >= QLatin1Char('1') &&
                    deviceName.back() <= QLatin1Char('9'));
        }

        bool SplitSafeRelativePath(
            QString path,
            QStringList& segments,
            QString& errorMessage)
        {
            path.replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (path.trimmed().isEmpty())
            {
                errorMessage = QStringLiteral("Enter a workspace-relative path.");
                return false;
            }
            if (path.startsWith(QLatin1Char('/')) ||
                (path.size() >= 2 && path[1] == QLatin1Char(':')))
            {
                errorMessage = QStringLiteral(
                    "Use a path relative to the open project; absolute paths are not allowed.");
                return false;
            }

            segments = path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
            for (const QString& segment : segments)
            {
                if (!IsSafePathSegment(segment))
                {
                    errorMessage = QStringLiteral(
                        "The path contains an empty, unsafe, or reserved name: %1")
                        .arg(segment);
                    return false;
                }
            }
            return !segments.isEmpty();
        }

        QString QuotedName(const QString& name)
        {
            return QStringLiteral("\"") + name + QStringLiteral("\"");
        }

        Infrastructure::Generation::CollisionDecision PreviewCollision(
            QWidget* parent,
            const std::filesystem::path& relativePath,
            const std::string& existing,
            const std::string& proposed)
        {
            QDialog dialog(parent);
            dialog.setWindowTitle(QStringLiteral("File already exists"));
            FitDialogToAvailableScreen(dialog, QSize(1000, 700));

            auto* layout = new QVBoxLayout(&dialog);
            auto* heading = new QLabel(
                QStringLiteral("The destination already exists: %1\n"
                    "Review both versions before choosing an action.")
                    .arg(ToQString(relativePath)),
                &dialog);
            layout->addWidget(heading);

            auto* splitter = new QSplitter(Qt::Horizontal, &dialog);
            auto* existingPanel = new QWidget(splitter);
            auto* existingLayout = new QVBoxLayout(existingPanel);
            existingLayout->setContentsMargins(0, 0, 0, 0);
            existingLayout->addWidget(new QLabel(
                QStringLiteral("Existing file"), existingPanel));
            auto* existingEditor = new QPlainTextEdit(existingPanel);
            existingLayout->addWidget(existingEditor, 1);

            auto* proposedPanel = new QWidget(splitter);
            auto* proposedLayout = new QVBoxLayout(proposedPanel);
            proposedLayout->setContentsMargins(0, 0, 0, 0);
            proposedLayout->addWidget(new QLabel(
                QStringLiteral("Proposed file"), proposedPanel));
            auto* proposedEditor = new QPlainTextEdit(proposedPanel);
            proposedLayout->addWidget(proposedEditor, 1);
            existingEditor->setReadOnly(true);
            proposedEditor->setReadOnly(true);
            existingEditor->setPlainText(QString::fromUtf8(
                existing.data(), static_cast<qsizetype>(existing.size())));
            proposedEditor->setPlainText(QString::fromUtf8(
                proposed.data(), static_cast<qsizetype>(proposed.size())));
            existingEditor->setPlaceholderText(QStringLiteral("(empty file)"));
            proposedEditor->setPlaceholderText(QStringLiteral("(empty file)"));
            splitter->setStretchFactor(0, 1);
            splitter->setStretchFactor(1, 1);
            layout->addWidget(splitter, 1);

            auto* buttons = new QDialogButtonBox(&dialog);
            auto* replace = buttons->addButton(
                QStringLiteral("Replace file"), QDialogButtonBox::AcceptRole);
            auto* skip = buttons->addButton(
                QStringLiteral("Keep existing / skip"), QDialogButtonBox::ActionRole);
            auto* stop = buttons->addButton(
                QStringLiteral("Stop generation"), QDialogButtonBox::RejectRole);
            layout->addWidget(buttons);

            Infrastructure::Generation::CollisionDecision decision =
                Infrastructure::Generation::CollisionDecision::Stop;
            QObject::connect(replace, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::CollisionDecision::Replace;
                dialog.accept();
            });
            QObject::connect(skip, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::CollisionDecision::Skip;
                dialog.accept();
            });
            QObject::connect(stop, &QPushButton::clicked, &dialog, [&]
            {
                decision = Infrastructure::Generation::CollisionDecision::Stop;
                dialog.reject();
            });
            dialog.exec();
            return decision;
        }

        Infrastructure::Generation::FailureDecision AskFailureAction(
            QWidget* parent,
            const std::filesystem::path& relativePath,
            const std::string& cause)
        {
            QMessageBox box(parent);
            box.setIcon(QMessageBox::Critical);
            box.setWindowTitle(QStringLiteral("Generation paused"));
            box.setText(QStringLiteral("Could not apply: %1")
                .arg(ToQString(relativePath)));
            box.setInformativeText(QString::fromUtf8(
                cause.data(), static_cast<qsizetype>(cause.size())));

            auto* retry = box.addButton(QStringLiteral("Retry"), QMessageBox::AcceptRole);
            auto* skip = box.addButton(QStringLiteral("Skip and continue"), QMessageBox::DestructiveRole);
            auto* stop = box.addButton(QStringLiteral("Stop"), QMessageBox::RejectRole);
            box.setDefaultButton(stop);
            box.exec();

            if (box.clickedButton() == retry)
            {
                return Infrastructure::Generation::FailureDecision::Retry;
            }
            if (box.clickedButton() == skip)
            {
                return Infrastructure::Generation::FailureDecision::Skip;
            }
            return Infrastructure::Generation::FailureDecision::Stop;
        }
    }

    GenerateDialog::GenerateDialog(
        QString workspaceRoot,
        QWidget* parent)
        :
        QDialog(parent),
        m_workspaceRoot(std::move(workspaceRoot))
    {
        setWindowTitle(QStringLiteral("Generate from Command"));

        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(
            QStringLiteral("Choose a command, path, or file to preview changes."),
            this));

        m_modeCombo = new QComboBox(this);
        m_modeCombo->addItems({
            QStringLiteral("Command"),
            QStringLiteral("Generate Path"),
            QStringLiteral("Generate File"),
            QStringLiteral("Import Code Package / Component")});
        auto* modeForm = new QFormLayout();
        modeForm->addRow(QStringLiteral("Create"), m_modeCombo);
        layout->addLayout(modeForm);

        m_inputStack = new QStackedWidget(this);

        m_commandEditor = new QPlainTextEdit(m_inputStack);
        m_commandEditor->setObjectName(QStringLiteral("GenerateCommandEditor"));
        m_commandEditor->setPlaceholderText(QStringLiteral(
            "generate {\n"
            "  branch(Engine) {\n"
            "    subbranch(src) {\n"
            "      folder(Renderer) {\n"
            "        file(Renderer.cpp) = \"\"\"\n"
            "// implementation\n"
            "\"\"\"\n"
            "      }\n"
            "    }\n"
            "  }\n"
            "}"));
        m_inputStack->addWidget(m_commandEditor);

        auto* pathForm = new QWidget(m_inputStack);
        auto* pathLayout = new QFormLayout(pathForm);
        m_pathEdit = new QLineEdit(pathForm);
        m_pathEdit->setObjectName(QStringLiteral("GeneratePathEdit"));
        m_pathEdit->setPlaceholderText(QStringLiteral("src/Engine/Renderer"));
        pathLayout->addRow(QStringLiteral("Project-relative path"), m_pathEdit);
        pathLayout->addRow(new QLabel(
            QStringLiteral("Creates the directory path exactly as entered."),
            pathForm));
        m_inputStack->addWidget(pathForm);

        auto* fileForm = new QWidget(m_inputStack);
        auto* fileLayout = new QFormLayout(fileForm);
        m_filePathEdit = new QLineEdit(fileForm);
        m_filePathEdit->setObjectName(QStringLiteral("GenerateFilePathEdit"));
        m_filePathEdit->setPlaceholderText(QStringLiteral("src/Engine/Renderer.cpp"));
        fileLayout->addRow(QStringLiteral("Project-relative file path"), m_filePathEdit);
        m_fileContentEdit = new QPlainTextEdit(fileForm);
        m_fileContentEdit->setObjectName(QStringLiteral("GenerateFileContentEdit"));
        m_fileContentEdit->setPlaceholderText(
            QStringLiteral("Leave empty to create an empty placeholder file."));
        m_fileContentEdit->setMinimumHeight(150);
        fileLayout->addRow(QStringLiteral("Initial contents"), m_fileContentEdit);
        m_inputStack->addWidget(fileForm);

        auto* packageForm = new QWidget(m_inputStack);
        auto* packageLayout = new QVBoxLayout(packageForm);
        packageLayout->setContentsMargins(0, 0, 0, 0);
        auto* packagePathRow = new QHBoxLayout();
        m_packageManifestEdit = new QLineEdit(packageForm);
        m_packageManifestEdit->setObjectName(QStringLiteral("CodePackageManifestEdit"));
        m_packageManifestEdit->setPlaceholderText(QStringLiteral("Select a .bfpackage.json manifest"));
        auto* browsePackageButton = new QPushButton(QStringLiteral("Browse..."), packageForm);
        packagePathRow->addWidget(m_packageManifestEdit, 1);
        packagePathRow->addWidget(browsePackageButton);
        packageLayout->addLayout(packagePathRow);
        packageLayout->addWidget(new QLabel(
            QStringLiteral("Package files are previewed as project-relative changes. No package scripts or dependency installers are run."),
            packageForm));
        m_packageInfoLabel = new QLabel(packageForm);
        m_packageInfoLabel->setWordWrap(true);
        packageLayout->addWidget(m_packageInfoLabel);
        m_inputStack->addWidget(packageForm);
        layout->addWidget(m_inputStack, 1);

        auto* buttonsRow = new QHBoxLayout();
        auto* previewButton = new QPushButton(QStringLiteral("Preview command"), this);
        m_addFileButton = new QPushButton(QStringLiteral("Add File to Plan..."), this);
        m_addFileButton->setEnabled(false);
        m_scheduleRemovalButton = new QPushButton(
            QStringLiteral("Schedule Removal..."), this);
        m_scheduleRemovalButton->setEnabled(false);
        m_removePlanEntryButton = new QPushButton(
            QStringLiteral("Remove Selected from Plan"), this);
        m_removePlanEntryButton->setEnabled(false);
        m_applyButton = new QPushButton(QStringLiteral("Apply plan"), this);
        m_applyButton->setEnabled(false);
        buttonsRow->addWidget(previewButton);
        buttonsRow->addWidget(m_addFileButton);
        buttonsRow->addWidget(m_scheduleRemovalButton);
        buttonsRow->addWidget(m_removePlanEntryButton);
        buttonsRow->addWidget(m_applyButton);
        buttonsRow->addStretch();
        layout->addLayout(buttonsRow);

        auto* previewSplitter = new QSplitter(Qt::Horizontal, this);
        m_planTree = new QTreeWidget(previewSplitter);
        m_planTree->setColumnCount(3);
        m_planTree->setHeaderLabels({
            QStringLiteral("Workspace-relative path"),
            QStringLiteral("Action"),
            QStringLiteral("Content bytes")});
        m_planTree->setSelectionMode(QAbstractItemView::SingleSelection);
        m_planTree->setUniformRowHeights(true);

        auto* contentPanel = new QWidget(previewSplitter);
        auto* contentLayout = new QVBoxLayout(contentPanel);
        contentLayout->setContentsMargins(0, 0, 0, 0);
        m_contentPreviewLabel = new QLabel(
            QStringLiteral("Select a file to preview its generated contents."),
            contentPanel);
        m_contentPreviewLabel->setWordWrap(true);
        contentLayout->addWidget(m_contentPreviewLabel);

        m_contentPreview = new QPlainTextEdit(contentPanel);
        m_contentPreview->setReadOnly(true);
        m_contentPreview->setLineWrapMode(QPlainTextEdit::NoWrap);
        m_contentPreview->setPlaceholderText(
            QStringLiteral("(empty placeholder file)"));
        QFont previewFont = m_contentPreview->font();
        previewFont.setStyleHint(QFont::Monospace);
        m_contentPreview->setFont(previewFont);
        contentLayout->addWidget(m_contentPreview, 1);

        previewSplitter->setStretchFactor(0, 3);
        previewSplitter->setStretchFactor(1, 2);
        layout->addWidget(previewSplitter, 2);

        m_statusLabel = new QLabel(this);
        m_statusLabel->setWordWrap(true);
        layout->addWidget(m_statusLabel);

        auto* closeButtons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        QObject::connect(closeButtons, &QDialogButtonBox::rejected,
            this, &QDialog::reject);
        layout->addWidget(closeButtons);

        QObject::connect(previewButton, &QPushButton::clicked,
            this, [this] { PreviewCommand(); });
        QObject::connect(m_applyButton, &QPushButton::clicked,
            this, [this] { ApplyPlan(); });
        QObject::connect(m_addFileButton, &QPushButton::clicked,
            this, [this] { AddFileToPlan(); });
        QObject::connect(m_scheduleRemovalButton, &QPushButton::clicked,
            this, [this] { ScheduleFileRemoval(); });
        QObject::connect(m_removePlanEntryButton, &QPushButton::clicked,
            this, [this] { RemoveSelectedPlanEntry(); });
        QObject::connect(m_planTree, &QTreeWidget::currentItemChanged,
            this, [this](QTreeWidgetItem* current, QTreeWidgetItem*)
            {
                m_contentPreview->clear();
                m_contentPreview->setPlaceholderText(
                    QStringLiteral("(empty placeholder file)"));
                m_removePlanEntryButton->setEnabled(false);
                if (current == nullptr || !m_plan)
                {
                    m_contentPreviewLabel->setText(
                        QStringLiteral("Select a file to preview its generated contents."));
                    return;
                }

                const qulonglong entryIndex =
                    current->data(0, Qt::UserRole).toULongLong();
                if (entryIndex >= m_plan->Entries().size())
                {
                    return;
                }

                const auto& entry = m_plan->Entries()[
                    static_cast<std::size_t>(entryIndex)];
                if (entry.Kind == Application::Generation::GenerationEntryKind::Directory)
                {
                    m_contentPreviewLabel->setText(
                        QStringLiteral("Directory: %1")
                            .arg(ToQString(entry.RelativePath)));
                    return;
                }

                m_removePlanEntryButton->setEnabled(true);

                if (entry.Kind == Application::Generation::GenerationEntryKind::RemoveFile)
                {
                    m_contentPreviewLabel->setText(
                        QStringLiteral("Existing file scheduled for removal: %1")
                            .arg(ToQString(entry.RelativePath)));
                    const QString absolutePath = QDir(m_workspaceRoot)
                        .filePath(ToQString(entry.RelativePath));
                    QFile existingFile(absolutePath);
                    if (!existingFile.open(QIODevice::ReadOnly))
                    {
                        m_contentPreview->setPlaceholderText(
                            QStringLiteral("The file will be checked and previewed before removal is confirmed.\n%1")
                                .arg(existingFile.errorString()));
                        return;
                    }
                    const QByteArray existingContents = existingFile.readAll();
                    m_contentPreview->setPlainText(QString::fromUtf8(existingContents));
                    return;
                }

                m_contentPreviewLabel->setText(
                    QStringLiteral("File contents: %1")
                        .arg(ToQString(entry.RelativePath)));
                if (entry.Content && !entry.Content->empty())
                {
                    m_contentPreview->setPlainText(QString::fromUtf8(
                        entry.Content->data(),
                        static_cast<qsizetype>(entry.Content->size())));
                }
            });
        QObject::connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int index)
            {
                m_inputStack->setCurrentIndex(index);
                InvalidatePreview();
            });
        QObject::connect(m_commandEditor, &QPlainTextEdit::textChanged,
            this, [this] { InvalidatePreview(); });
        QObject::connect(m_pathEdit, &QLineEdit::textChanged,
            this, [this] { InvalidatePreview(); });
        QObject::connect(m_filePathEdit, &QLineEdit::textChanged,
            this, [this] { InvalidatePreview(); });
        QObject::connect(m_fileContentEdit, &QPlainTextEdit::textChanged,
            this, [this] { InvalidatePreview(); });
        QObject::connect(m_packageManifestEdit, &QLineEdit::textChanged,
            this, [this] { InvalidatePreview(); });
        QObject::connect(browsePackageButton, &QPushButton::clicked,
            this, [this] { SelectPackageManifest(); });

        FitDialogToAvailableScreen(*this, QSize(1000, 760));
    }

    void GenerateDialog::InvalidatePreview()
    {
        m_plan.reset();
        m_executionSummary.clear();
        m_applyButton->setEnabled(false);
        m_addFileButton->setEnabled(false);
        m_scheduleRemovalButton->setEnabled(false);
        m_removePlanEntryButton->setEnabled(false);
        m_planTree->clear();
        m_contentPreview->clear();
        m_contentPreviewLabel->setText(
            QStringLiteral("Select a file to preview its generated contents."));
        if (m_packageInfoLabel != nullptr)
        {
            m_packageInfoLabel->clear();
        }
        m_statusLabel->setText(QStringLiteral(
            "Input changed; preview it again before applying."));
    }

    void GenerateDialog::SelectPackageManifest()
    {
        QFileDialog dialog(this, QStringLiteral("Select a BootstrapForge code package"));
        dialog.setOption(QFileDialog::DontUseNativeDialog, true);
        dialog.setFileMode(QFileDialog::ExistingFile);
        dialog.setNameFilter(QStringLiteral("BootstrapForge package manifests (*.bfpackage.json *.json);;All files (*.*)"));
        dialog.setDirectory(m_workspaceRoot);
        if (dialog.exec() == QDialog::Accepted && !dialog.selectedFiles().isEmpty())
        {
            m_packageManifestEdit->setText(dialog.selectedFiles().front());
        }
    }

    QString GenerateDialog::BuildCommandSource(QString& errorMessage) const
    {
        errorMessage.clear();
        if (m_modeCombo->currentIndex() == 0)
        {
            return m_commandEditor->toPlainText();
        }

        QStringList segments;
        const bool isFile = m_modeCombo->currentIndex() == 2;
        const QString path = isFile ? m_filePathEdit->text() : m_pathEdit->text();
        if (!SplitSafeRelativePath(path, segments, errorMessage))
        {
            return {};
        }

        const QString content = isFile ? m_fileContentEdit->toPlainText() : QString{};
        if (isFile && content.contains(QStringLiteral("\"\"\"")))
        {
            errorMessage = QStringLiteral(
                "File contents cannot contain the triple-quote delimiter used by generate commands.");
            return {};
        }

        QString declaration;
        if (isFile)
        {
            const QString fileName = segments.takeLast();
            declaration = QStringLiteral("file(%1)").arg(QuotedName(fileName));
            if (!content.isEmpty())
            {
                declaration += QStringLiteral(" = \"\"\"") + content +
                    QStringLiteral("\"\"\"");
            }
        }
        else
        {
            const QString leaf = segments.takeLast();
            declaration = QStringLiteral("folder(%1) {}").arg(QuotedName(leaf));
        }

        QString source = QStringLiteral("generate {\n");
        QString indent = QStringLiteral("  ");
        for (const QString& segment : segments)
        {
            source += indent + QStringLiteral("folder(%1) {\n")
                .arg(QuotedName(segment));
            indent += QStringLiteral("  ");
        }
        source += indent + declaration + QLatin1Char('\n');
        for (qsizetype index = 0; index < segments.size(); ++index)
        {
            indent.chop(2);
            source += indent + QStringLiteral("}\n");
        }
        source += QStringLiteral("}");
        return source;
    }

    QString GenerateDialog::ExecutionSummary() const
    {
        return m_executionSummary;
    }

    void GenerateDialog::PreviewCommand()
    {
        m_plan.reset();
        m_executionSummary.clear();
        m_applyButton->setEnabled(false);
        m_addFileButton->setEnabled(false);
        m_scheduleRemovalButton->setEnabled(false);
        m_removePlanEntryButton->setEnabled(false);
        m_planTree->clear();
        m_contentPreview->clear();
        m_contentPreviewLabel->setText(
            QStringLiteral("Select a file to preview its generated contents."));
        QString planOrigin;

        if (m_modeCombo->currentIndex() == 3)
        {
            const QString manifestPath = m_packageManifestEdit->text().trimmed();
            if (manifestPath.isEmpty())
            {
                m_statusLabel->setText(QStringLiteral(
                    "Select a package manifest; nothing was changed."));
                return;
            }

            std::string error;
            Infrastructure::Generation::CodePackageLoader loader;
            auto package = loader.Load(ToFilesystemPath(manifestPath), error);
            if (!package)
            {
                m_statusLabel->setText(QStringLiteral(
                    "Package invalid; nothing was changed.\n%1")
                    .arg(QString::fromStdString(error)));
                return;
            }

            QStringList dependencies;
            for (const std::string& dependency : package->Info.Dependencies)
            {
                dependencies.push_back(QString::fromStdString(dependency));
            }
            const QString dependencyText = dependencies.isEmpty()
                ? QStringLiteral("None declared")
                : dependencies.join(QStringLiteral(", "));
            planOrigin = QStringLiteral("Package: %1 (%2 %3)\nDependencies: %4")
                .arg(QString::fromStdString(package->Info.Name),
                    QString::fromStdString(package->Info.Kind),
                    QString::fromStdString(package->Info.Version),
                    dependencyText);
            if (!package->Info.Description.empty())
            {
                planOrigin += QStringLiteral("\n%1")
                    .arg(QString::fromStdString(package->Info.Description));
            }
            m_packageInfoLabel->setText(planOrigin);
            m_plan = std::move(package->Plan);
        }
        else
        {
            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            QString errorMessage;
            const QString sourceText = BuildCommandSource(errorMessage);
            if (!errorMessage.isEmpty())
            {
                m_statusLabel->setText(QStringLiteral("Input invalid; nothing was changed.\n%1")
                    .arg(errorMessage));
                return;
            }
            const QByteArray source = sourceText.toUtf8();
            Architecture::Parsing::GenerateCommandParser parser(
                grammar,
                diagnostics,
                std::string_view(source.constData(), static_cast<std::size_t>(source.size())));
            auto command = parser.Parse();

            if (!command || diagnostics.HasErrors())
            {
                QStringList messages;
                for (const auto& diagnostic : diagnostics.Diagnostics().Diagnostics())
                {
                    messages.push_back(QString::fromStdString(diagnostic.Message()));
                }
                m_statusLabel->setText(QStringLiteral("Command invalid; nothing was changed.\n%1")
                    .arg(messages.join(QLatin1Char('\n'))));
                return;
            }

            Application::Generation::GenerationPlanner planner;
            m_plan = planner.Build(*command, diagnostics);
            if (!m_plan || diagnostics.HasErrors())
            {
                QStringList messages;
                for (const auto& diagnostic : diagnostics.Diagnostics().Diagnostics())
                {
                    messages.push_back(QString::fromStdString(diagnostic.Message()));
                }
                m_statusLabel->setText(QStringLiteral("Plan invalid; nothing was changed.\n%1")
                    .arg(messages.join(QLatin1Char('\n'))));
                return;
            }
        }

        if (!m_plan)
        {
            m_statusLabel->setText(QStringLiteral("No valid plan was produced; nothing was changed."));
            return;
        }

        RefreshPlanTree();

        m_statusLabel->setText(QStringLiteral("Validated %1 planned paths under %2.%3")
            .arg(m_plan->Entries().size())
            .arg(m_workspaceRoot)
            .arg(planOrigin.isEmpty() ? QString{} : QStringLiteral("\n\n%1").arg(planOrigin)));
        m_applyButton->setEnabled(true);
        m_addFileButton->setEnabled(true);
        m_scheduleRemovalButton->setEnabled(true);
    }

    void GenerateDialog::RefreshPlanTree()
    {
        m_planTree->clear();
        m_removePlanEntryButton->setEnabled(false);
        if (!m_plan)
        {
            return;
        }

        QTreeWidgetItem* firstFileItem = nullptr;
        for (std::size_t index = 0; index < m_plan->Entries().size(); ++index)
        {
            const auto& entry = m_plan->Entries()[index];
            QString contentBytes;
            if (entry.Content)
            {
                contentBytes = QString::number(
                    static_cast<qulonglong>(entry.Content->size()));
            }
            else if (entry.Kind ==
                Application::Generation::GenerationEntryKind::RemoveFile)
            {
                const QFileInfo existingFile(QDir(m_workspaceRoot).filePath(
                    ToQString(entry.RelativePath)));
                if (existingFile.isFile())
                {
                    contentBytes = QStringLiteral("%1 existing")
                        .arg(existingFile.size());
                }
            }
            auto* item = new QTreeWidgetItem({
                ToQString(entry.RelativePath),
                KindText(entry.Kind),
                contentBytes});
            item->setData(0, Qt::UserRole,
                QVariant::fromValue(static_cast<qulonglong>(index)));
            m_planTree->addTopLevelItem(item);
            if (firstFileItem == nullptr &&
                entry.Kind != Application::Generation::GenerationEntryKind::Directory)
            {
                firstFileItem = item;
            }
        }

        if (firstFileItem != nullptr)
        {
            m_planTree->setCurrentItem(firstFileItem);
        }
        else
        {
            m_contentPreview->clear();
            m_contentPreviewLabel->setText(
                QStringLiteral("Select a file to preview its generated contents."));
        }
    }

    void GenerateDialog::AddFileToPlan()
    {
        if (!m_plan)
        {
            return;
        }

        bool accepted = false;
        const QString path = QInputDialog::getText(
            this,
            QStringLiteral("Add file to plan"),
            QStringLiteral("Workspace-relative file path:"),
            QLineEdit::Normal,
            QString{},
            &accepted).trimmed();
        if (!accepted)
        {
            return;
        }

        QStringList segments;
        QString pathError;
        if (!SplitSafeRelativePath(path, segments, pathError))
        {
            QMessageBox::warning(this, QStringLiteral("Invalid file path"), pathError);
            return;
        }

        const QString normalizedPath = segments.join(QLatin1Char('/'));
        if (!ValidatePlanFilePath(normalizedPath, pathError))
        {
            QMessageBox::warning(this, QStringLiteral("Conflicting plan paths"), pathError);
            return;
        }

        const QString content = QInputDialog::getMultiLineText(
            this,
            QStringLiteral("Initial file contents"),
            QStringLiteral("Enter contents, or leave blank for an empty placeholder:"),
            QString{},
            &accepted);
        if (!accepted)
        {
            return;
        }

        const QByteArray utf8 = content.toUtf8();
        m_plan->AddEntry({
            Application::Generation::GenerationEntryKind::File,
            ToFilesystemPath(normalizedPath),
            std::string(utf8.constData(), static_cast<std::size_t>(utf8.size())),
            {}});
        m_executionSummary.clear();
        RefreshPlanTree();
        m_applyButton->setEnabled(true);
        m_addFileButton->setEnabled(true);
        m_statusLabel->setText(QStringLiteral(
            "Added %1 to the plan. Apply will preview any existing file before changing it.")
            .arg(normalizedPath));
    }

    bool GenerateDialog::ValidatePlanFilePath(
        const QString& normalizedPath,
        QString& errorMessage) const
    {
        if (!m_plan)
        {
            errorMessage = QStringLiteral("Preview a command before editing its plan.");
            return false;
        }

        for (const auto& entry : m_plan->Entries())
        {
            const QString existingPath = NormalizePlanPath(
                ToQString(entry.RelativePath));
            if (QString::compare(
                    existingPath, normalizedPath, Qt::CaseInsensitive) == 0)
            {
                errorMessage = QStringLiteral(
                    "The plan already contains this path: %1").arg(existingPath);
                return false;
            }

            const QString pathWithSeparator = normalizedPath + QLatin1Char('/');
            const QString existingWithSeparator = existingPath + QLatin1Char('/');
            if (existingPath.startsWith(pathWithSeparator, Qt::CaseInsensitive))
            {
                errorMessage = QStringLiteral(
                    "A planned item is inside the path you entered: %1")
                    .arg(existingPath);
                return false;
            }
            if (entry.Kind != Application::Generation::GenerationEntryKind::Directory &&
                normalizedPath.startsWith(existingWithSeparator, Qt::CaseInsensitive))
            {
                errorMessage = QStringLiteral(
                    "A planned file blocks the parent path: %1")
                    .arg(existingPath);
                return false;
            }
        }
        return true;
    }

    void GenerateDialog::ScheduleFileRemoval()
    {
        if (!m_plan)
        {
            return;
        }

        bool accepted = false;
        const QString path = QInputDialog::getText(
            this,
            QStringLiteral("Schedule file removal"),
            QStringLiteral("Workspace-relative path of the existing file:"),
            QLineEdit::Normal,
            QString{},
            &accepted).trimmed();
        if (!accepted)
        {
            return;
        }

        QStringList segments;
        QString errorMessage;
        if (!SplitSafeRelativePath(path, segments, errorMessage))
        {
            QMessageBox::warning(this, QStringLiteral("Invalid file path"), errorMessage);
            return;
        }
        const QString normalizedPath = segments.join(QLatin1Char('/'));
        if (!ValidatePlanFilePath(normalizedPath, errorMessage))
        {
            QMessageBox::warning(this, QStringLiteral("Conflicting plan paths"), errorMessage);
            return;
        }

        const QString absolutePath = QDir(m_workspaceRoot).filePath(normalizedPath);
        const QFileInfo target(absolutePath);
        if (!target.exists() || !target.isFile() || target.isSymLink())
        {
            QMessageBox::warning(
                this,
                QStringLiteral("File not found"),
                QStringLiteral("Choose an existing regular file inside the project. No change was made."));
            return;
        }

        m_plan->AddEntry({
            Application::Generation::GenerationEntryKind::RemoveFile,
            ToFilesystemPath(normalizedPath),
            std::nullopt,
            {}});
        m_executionSummary.clear();
        RefreshPlanTree();
        m_applyButton->setEnabled(true);
        m_addFileButton->setEnabled(true);
        m_scheduleRemovalButton->setEnabled(true);
        m_statusLabel->setText(QStringLiteral(
            "Scheduled %1 for removal. Its contents will be previewed before you confirm deletion.")
            .arg(normalizedPath));
    }

    void GenerateDialog::RemoveSelectedPlanEntry()
    {
        if (!m_plan)
        {
            return;
        }
        const auto* item = m_planTree->currentItem();
        if (item == nullptr)
        {
            return;
        }

        const qulonglong entryIndex = item->data(0, Qt::UserRole).toULongLong();
        if (entryIndex >= m_plan->Entries().size())
        {
            return;
        }
        const auto& entry = m_plan->Entries()[static_cast<std::size_t>(entryIndex)];
        if (entry.Kind == Application::Generation::GenerationEntryKind::Directory)
        {
            return;
        }

        const QString removedPath = ToQString(entry.RelativePath);
        if (!m_plan->RemoveEntry(static_cast<std::size_t>(entryIndex)))
        {
            return;
        }

        m_executionSummary.clear();
        RefreshPlanTree();
        m_applyButton->setEnabled(!m_plan->Entries().empty());
        m_addFileButton->setEnabled(true);
        m_scheduleRemovalButton->setEnabled(true);
        m_statusLabel->setText(QStringLiteral(
            "Removed %1 from the plan. No workspace file was deleted.")
            .arg(removedPath));
    }

    void GenerateDialog::ApplyPlan()
    {
        if (!m_plan)
        {
            return;
        }

        const auto removalCount = static_cast<qulonglong>(std::count_if(
            m_plan->Entries().begin(), m_plan->Entries().end(), [](const auto& entry)
            {
                return entry.Kind ==
                    Application::Generation::GenerationEntryKind::RemoveFile;
            }));
        QString confirmation = QStringLiteral(
            "Apply %1 planned paths to:\n\n%2?\n\n"
            "Existing directories will be reused. Existing files will be previewed before replacement.")
            .arg(m_plan->Entries().size())
            .arg(m_workspaceRoot);
        if (removalCount != 0)
        {
            confirmation += QStringLiteral(
                "\n\n%1 file(s) are marked for removal. Each file's contents will be shown, and you must confirm each removal.")
                .arg(removalCount);
        }

        const auto answer = QMessageBox::question(
            this,
            QStringLiteral("Apply generation plan"),
            confirmation,
            QMessageBox::Apply | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (answer != QMessageBox::Apply)
        {
            return;
        }

        Infrastructure::Generation::GenerationExecutor executor;
        const auto report = executor.Execute(
            *m_plan,
            ToFilesystemPath(m_workspaceRoot),
            [this](
                const std::filesystem::path& path,
                const std::string& existing,
                const std::string& proposed)
            {
                return PreviewCollision(this, path, existing, proposed);
            },
            [this](
                const std::filesystem::path& path,
                const std::string& cause)
            {
                return AskFailureAction(this, path, cause);
            },
            [this](
                const std::filesystem::path& path,
                const std::string& existing)
            {
                return PreviewRemoval(this, path, existing);
            });

        std::ostringstream summary;
        std::size_t completed = 0;
        std::size_t skipped = 0;
        for (const auto& step : report.Steps)
        {
            if (step.Succeeded && !step.Skipped)
            {
                ++completed;
                const bool removed = std::any_of(
                    m_plan->Entries().cbegin(),
                    m_plan->Entries().cend(),
                    [&step](const auto& entry)
                    {
                        return entry.RelativePath == step.RelativePath &&
                            entry.Kind == Application::Generation::GenerationEntryKind::RemoveFile;
                    });
                summary << (removed ? "Removed: " : "Applied: ")
                    << step.RelativePath.generic_string() << '\n';
            }
            if (step.Skipped)
            {
                ++skipped;
                summary << "Skipped: " << step.RelativePath.generic_string() << '\n';
            }
            else if (!step.Succeeded)
            {
                summary << "Failed: " << step.RelativePath.generic_string()
                    << " — " << step.Detail << '\n';
            }
        }
        summary << "Applied operations: " << completed
            << "; skipped: " << skipped
            << (report.Stopped ? "; stopped with remaining work frozen." : "; plan finished.");

        m_executionSummary = QString::fromStdString(summary.str());
        m_statusLabel->setText(m_executionSummary);
        m_applyButton->setEnabled(false);
    }
}
