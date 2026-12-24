#include "mainwindow.h"
#if defined(BCDSCRIBE_HAVE_HIVEX) && !defined(_WIN32)
#include <hivex.h>
#else
#include "bcd_win32_hive.h"
#endif
#include "bcddevice.h"
#include "vhddevice.h"
#include <QAbstractItemView>
#include <QApplication>
#include <QByteArray>
#include <QComboBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QCompleter>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFont>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMenu>
#include <QPalette>
#include <QProcess>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSettings>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QShortcut>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBrowser>
#include <QTemporaryFile>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <algorithm>
#include <climits>

#ifdef Q_OS_LINUX
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#ifndef BCDSCRIBE_GITHUB_REPOSITORY
#define BCDSCRIBE_GITHUB_REPOSITORY "UsefulVideos/BCDScribe"
#endif

static QString bcd_element_name(const QString &id, quint32 objectType);
static QString bcdedit_option_name(const QString &id, quint32 objectType);
static bool is_bcd_boolean_element(const QString &id);
static QString bcd_boolean_value_text(hive_h *hive, hive_value_h value);
static QString bcd_policy_value_text(hive_h *hive, hive_value_h value, const QString &id);
static QString bcd_display_message_value_text(hive_h *hive, hive_value_h value);
static QString bcd_numeric_value_text(hive_h *hive, hive_value_h value);
static QString bcd_integer_list_value_text(hive_h *hive, hive_value_h value);
static QString bcd_string_value_text(hive_h *hive, hive_value_h value);
static QStringList bcd_reference_values(hive_h *hive, hive_value_h value);
static QString bcd_reference_value_text(hive_h *hive, hive_value_h value);
static QString value_data_text(hive_h *hive, hive_value_h value);
static QString bcd_catalog_option_name(const QString &id);

static bool preserveUserConfigOwnership(const QString &settingsFile) {
#ifdef Q_OS_LINUX
    if (geteuid() != 0)
        return true;

    bool validUid = false;
    uint uid = qEnvironmentVariable("PKEXEC_UID").toUInt(&validUid);
    if (!validUid)
        uid = qEnvironmentVariable("SUDO_UID").toUInt(&validUid);
    if (!validUid)
        return true;

    const passwd *user = getpwuid(static_cast<uid_t>(uid));
    if (!user)
        return false;

    const QByteArray filePath = QFile::encodeName(settingsFile);
    if (chown(filePath.constData(), user->pw_uid, user->pw_gid) == -1)
        return false;

    const QFileInfo directoryInfo(QFileInfo(settingsFile).absolutePath());
    if (directoryInfo.ownerId() == 0) {
        const QByteArray directoryPath = QFile::encodeName(directoryInfo.absoluteFilePath());
        if (chown(directoryPath.constData(), user->pw_uid, user->pw_gid) == -1)
            return false;
    }
#else
    Q_UNUSED(settingsFile);
#endif
    return true;
}

static QString desktopUserHome() {
    QString userHome = QDir::homePath();
#ifdef Q_OS_LINUX
    bool uidValid = false;
    uint uid = qEnvironmentVariable("PKEXEC_UID").toUInt(&uidValid);
    if (!uidValid)
        uid = qEnvironmentVariable("SUDO_UID").toUInt(&uidValid);
    const passwd *user = uidValid ? getpwuid(static_cast<uid_t>(uid)) : nullptr;
    if (user && user->pw_dir)
        userHome = QString::fromLocal8Bit(user->pw_dir);
#endif
    return userHome;
}

static QString desktopConfigHome() {
    QString configHome = qEnvironmentVariable("BCDSCRIBE_USER_CONFIG_HOME").trimmed();
    if (configHome.isEmpty())
        configHome = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    return configHome.isEmpty()
        ? QDir(desktopUserHome()).filePath(QStringLiteral(".config"))
        : configHome;
}

static QColor gtkColorValue(const QString &value) {
    const QString normalized = value.trimmed();
    QColor color(normalized);
    if (color.isValid())
        return color;

    static const QRegularExpression rgbExpression(
        QStringLiteral("rgba?\\(\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})"));
    const QRegularExpressionMatch match = rgbExpression.match(normalized);
    if (!match.hasMatch())
        return {};
    const int red = match.captured(1).toInt();
    const int green = match.captured(2).toInt();
    const int blue = match.captured(3).toInt();
    if (red > 255 || green > 255 || blue > 255)
        return {};
    return QColor(red, green, blue);
}

static QColor gtkAccentFromFile(const QString &filePath) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    const QString contents = QString::fromUtf8(file.readAll());
    for (const QString &name : {QStringLiteral("accent_bg_color"),
                                QStringLiteral("accent_color"),
                                QStringLiteral("theme_selected_bg_color"),
                                QStringLiteral("selected_bg_color")}) {
        const QRegularExpression expression(
            QStringLiteral("(?:@define-color\\s+%1\\s+|%1\\s*:\\s*)"
                           "(#[0-9A-Fa-f]{3,8}|rgba?\\([^)]*\\))")
                .arg(QRegularExpression::escape(name)));
        const QRegularExpressionMatch match = expression.match(contents);
        if (match.hasMatch()) {
            const QColor color = gtkColorValue(match.captured(1));
            if (color.isValid())
                return color;
        }
    }
    return {};
}

static QColor desktopAccentColor(const QPalette &qtPalette) {
    const QString configHome = desktopConfigHome();
    QString themeName = qEnvironmentVariable("GTK_THEME").section(QLatin1Char(':'), 0, 0).trimmed();
    if (themeName.isEmpty()) {
        for (const QString &version : {QStringLiteral("gtk-4.0"), QStringLiteral("gtk-3.0")}) {
            QSettings settings(QDir(configHome).filePath(version + QStringLiteral("/settings.ini")),
                               QSettings::IniFormat);
            themeName = settings.value(QStringLiteral("Settings/gtk-theme-name")).toString().trimmed();
            if (!themeName.isEmpty())
                break;
        }
    }

    const QString userHome = desktopUserHome();
    const QString dataHome = qEnvironmentVariable("XDG_DATA_HOME").trimmed().isEmpty()
        ? QDir(userHome).filePath(QStringLiteral(".local/share"))
        : qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    const QStringList themeRoots = {
        QDir(userHome).filePath(QStringLiteral(".themes")),
        QDir(dataHome).filePath(QStringLiteral("themes")),
        QStringLiteral("/usr/local/share/themes"),
        QStringLiteral("/usr/share/themes")
    };

    QStringList gtkFiles;
    for (const QString &version : {QStringLiteral("gtk-4.0"), QStringLiteral("gtk-3.0")}) {
        gtkFiles.append(QDir(configHome).filePath(version + QStringLiteral("/gtk.css")));
        if (!themeName.isEmpty()) {
            for (const QString &root : themeRoots)
                gtkFiles.append(QDir(root).filePath(themeName + QLatin1Char('/') + version + QStringLiteral("/gtk.css")));
        }
    }

    const QString gtk2RcFiles = qEnvironmentVariable("GTK2_RC_FILES").trimmed();
    if (!gtk2RcFiles.isEmpty())
        gtkFiles.append(gtk2RcFiles.split(QLatin1Char(':'), Qt::SkipEmptyParts));
    gtkFiles.append(QDir(configHome).filePath(QStringLiteral("gtk-2.0/gtkrc")));
    gtkFiles.append(QDir(userHome).filePath(QStringLiteral(".gtkrc-2.0")));
    if (!themeName.isEmpty()) {
        for (const QString &root : themeRoots)
            gtkFiles.append(QDir(root).filePath(themeName + QStringLiteral("/gtk-2.0/gtkrc")));
    }
    for (const QString &filePath : gtkFiles) {
        const QColor color = gtkAccentFromFile(filePath);
        if (color.isValid())
            return color;
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    const QColor accent = qtPalette.color(QPalette::Accent);
    if (accent.isValid())
        return accent;
#endif
    return qtPalette.color(QPalette::Highlight);
}

struct HotkeySpec {
    const char *id;
    const char *label;
    const char *defaultSequence;
    const char *scope;
};

static const QVector<HotkeySpec> &hotkey_specs() {
    static const QVector<HotkeySpec> specs = {
        {"openStore", "Open store", "Ctrl+O", "window"},
        {"saveStore", "Save store", "Ctrl+S", "window"},
        {"createStore", "Create BCD store", "Ctrl+Shift+N", "window"},
        {"createEntry", "Create boot entry", "Ctrl+N", "tree"},
        {"setDefaultEntry", "Set selected entry as default", "Ctrl+Shift+D", "tree"},
        {"copyIdentifier", "Copy boot entry identifier", "Ctrl+Shift+C", "tree"},
        {"copyEntry", "Copy boot entry", "Ctrl+C", "tree"},
        {"cutEntry", "Cut boot entry", "Ctrl+X", "tree"},
        {"pasteEntry", "Paste boot entry", "Ctrl+V", "tree"},
        {"deleteEntry", "Delete boot entry", "Delete", "tree"},
        {"newField", "Create BCD field", "Ctrl+Shift+A", "table"},
        {"copyField", "Copy field name", "Ctrl+Shift+F", "table"},
        {"copyValue", "Copy field value", "Ctrl+C", "table"},
        {"editValue", "Edit selected value", "F2", "table"},
        {"copyElement", "Copy BCD element", "Ctrl+Shift+C", "table"},
        {"cutElement", "Cut BCD element", "Ctrl+X", "table"},
        {"pasteElement", "Paste BCD element", "Ctrl+V", "table"},
        {"deleteElement", "Delete BCD element", "Shift+Delete", "table"}
    };
    return specs;
}

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    systemStyleName = QApplication::style()->objectName();
    systemPalette = QApplication::palette();
    setupUI();
}

MainWindow::~MainWindow() {
    if (hive)
        hivex_close(hive);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (confirmDiscardChanges())
        event->accept();
    else
        event->ignore();
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::StyleChange) {
        updateThemeIndicator();
    }
}

void MainWindow::updateThemeIndicator() {
    QLabel *infoLabel = findChild<QLabel *>(QStringLiteral("headingInfoLabel"));
    if (!infoLabel)
        return;

    QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP").trimmed();
    if (desktop.isEmpty())
        desktop = qEnvironmentVariable("XDG_SESSION_DESKTOP").trimmed();
    const QString normalizedDesktop = desktop.toLower();
    QString desktopToolkit = QStringLiteral("desktop toolkit unknown");
    if (normalizedDesktop.contains(QStringLiteral("kde")) ||
        normalizedDesktop.contains(QStringLiteral("plasma")) ||
        normalizedDesktop.contains(QStringLiteral("lxqt")) ||
        normalizedDesktop.contains(QStringLiteral("deepin")) ||
        normalizedDesktop.contains(QStringLiteral("ukui")) ||
        normalizedDesktop.contains(QStringLiteral("trinity"))) {
        desktopToolkit = QStringLiteral("Qt desktop");
    } else if (normalizedDesktop.contains(QStringLiteral("gnome")) ||
               normalizedDesktop.contains(QStringLiteral("xfce")) ||
               normalizedDesktop.contains(QStringLiteral("cinnamon")) ||
               normalizedDesktop.contains(QStringLiteral("mate")) ||
               normalizedDesktop.contains(QStringLiteral("budgie")) ||
               normalizedDesktop.contains(QStringLiteral("pantheon")) ||
               normalizedDesktop.contains(QStringLiteral("lxde"))) {
        desktopToolkit = QStringLiteral("GTK desktop");
    }

    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    const QString style = QApplication::style()->objectName();
    const QString styleName = style.isEmpty() ? QStringLiteral("system style") : style;
    const QString desktopName = desktop.isEmpty()
        ? QStringLiteral("unknown desktop") : desktop;
    QString configHome = qEnvironmentVariable("BCDSCRIBE_USER_CONFIG_HOME").trimmed();
    if (configHome.isEmpty())
        configHome = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    if (configHome.isEmpty()) {
        QString userHome = QDir::homePath();
#ifdef Q_OS_LINUX
        bool uidValid = false;
        uint configUid = qEnvironmentVariable("PKEXEC_UID").toUInt(&uidValid);
        if (!uidValid)
            configUid = qEnvironmentVariable("SUDO_UID").toUInt(&uidValid);
        const passwd *sessionUser = uidValid ? getpwuid(static_cast<uid_t>(configUid)) : nullptr;
        if (sessionUser && sessionUser->pw_dir)
            userHome = QString::fromLocal8Bit(sessionUser->pw_dir);
#endif
        configHome = QDir(userHome).filePath(QStringLiteral(".config"));
    }

    QString themeName;
    if (desktopToolkit == QStringLiteral("GTK desktop")) {
        themeName = qEnvironmentVariable("GTK_THEME").section(QLatin1Char(':'), 0, 0).trimmed();
        for (const QString &gtkVersion : {QStringLiteral("gtk-4.0"), QStringLiteral("gtk-3.0")}) {
            if (!themeName.isEmpty())
                break;
            QSettings gtkSettings(
                QDir(configHome).filePath(gtkVersion + QStringLiteral("/settings.ini")),
                QSettings::IniFormat);
            themeName = gtkSettings.value(QStringLiteral("Settings/gtk-theme-name")).toString();
        }
    } else if (desktopToolkit == QStringLiteral("Qt desktop")) {
        QSettings kdeSettings(QDir(configHome).filePath(QStringLiteral("kdeglobals")),
                              QSettings::IniFormat);
        themeName = kdeSettings.value(QStringLiteral("General/ColorScheme")).toString();
    }
    if (themeName.isEmpty())
        themeName = styleName;
    const QString configuredScheme = QSettings(
        QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"))
        .value(QStringLiteral("theme/colorScheme"), QStringLiteral("system")).toString();
    const bool dark = configuredScheme == QStringLiteral("dark")
        ? true
        : configuredScheme == QStringLiteral("light")
            ? false
            : scheme == Qt::ColorScheme::Dark ||
                (scheme == Qt::ColorScheme::Unknown &&
                 QApplication::palette().color(QPalette::Window).lightness() < 128);
    const QString mode = dark ? QStringLiteral("Dark") : QStringLiteral("Light");
    infoLabel->setToolTip(QStringLiteral(
        "Windows Boot Configuration Data\n\n"
        "Application toolkit: Qt\nDesktop session: %1 (%2)\nSystem theme: %3\nQt widget style: %4\nAppearance: %5, detected from the system color scheme and palette.")
        .arg(desktopName, desktopToolkit, themeName, styleName, mode));
}

void MainWindow::setupUI() {
    QWidget *centralWidget = new QWidget(this);
    QVBoxLayout *mainLayout = new QVBoxLayout(centralWidget);
    mainLayout->setContentsMargins(12, 12, 12, 10);
    mainLayout->setSpacing(8);

    auto *heading = new QHBoxLayout();
    auto *titleLabel = new QLabel("BCD Store", this);
    QFont titleFont = titleLabel->font();
    titleFont.setPointSize(titleFont.pointSize() + 3);
    titleFont.setBold(true);
    titleLabel->setFont(titleFont);
    heading->addWidget(titleLabel);
    heading->addStretch();
    headingInfoLabel = new QLabel("Windows Boot Configuration Data", this);
    headingInfoLabel->setObjectName(QStringLiteral("headingInfoLabel"));
    headingInfoLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    heading->addWidget(headingInfoLabel);
    updateThemeIndicator();
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
            this, [this](Qt::ColorScheme) { updateThemeIndicator(); });
    mainLayout->addLayout(heading);

    QHBoxLayout *fileLayout = new QHBoxLayout();
    pathComboBox = new QComboBox(this);
    pathComboBox->setEditable(true);
    pathComboBox->setInsertPolicy(QComboBox::NoInsert);
    pathComboBox->setMaxVisibleItems(12);
    pathComboBox->setPlaceholderText("Type a path; existing folders will be suggested");
    auto *directoryModel = new QFileSystemModel(pathComboBox);
    directoryModel->setFilter(QDir::AllDirs | QDir::NoDotAndDotDot | QDir::Drives);
    directoryModel->setRootPath(QDir::rootPath());
    auto *pathCompleter = new QCompleter(directoryModel, pathComboBox);
    pathCompleter->setCompletionMode(QCompleter::PopupCompletion);
    pathCompleter->setCaseSensitivity(Qt::CaseSensitive);
    pathComboBox->setCompleter(pathCompleter);
    const QStringList recentPaths = QSettings(QStringLiteral("BCDScribe"),
                                               QStringLiteral("BCDScribe"))
        .value(QStringLiteral("recentBcdStores")).toStringList();
    pathComboBox->addItems(recentPaths);
    connect(pathComboBox->lineEdit(), &QLineEdit::textEdited, this,
            [this, recentPaths](const QString &typedPath) {
                QDir directory(typedPath.trimmed());
                const QFileInfoList subdirectories = directory.exists()
                    ? directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)
                    : QFileInfoList();

                const QSignalBlocker blocker(pathComboBox);
                pathComboBox->clear();
                pathComboBox->addItems(recentPaths);
                for (const QFileInfo &subdirectory : subdirectories) {
                    const QString path = subdirectory.absoluteFilePath();
                    if (pathComboBox->findText(path) < 0)
                        pathComboBox->addItem(path);
                }
                pathComboBox->setEditText(typedPath);
            });

    openButton = new QPushButton("Open Store...", this);
    saveButton = new QPushButton("Save", this);
    createStoreButton = new QPushButton("Create BCD Store...", this);
    fileLayout->addWidget(pathComboBox);
    fileLayout->addWidget(openButton);
    fileLayout->addWidget(saveButton);
    fileLayout->addWidget(createStoreButton);
    mainLayout->addLayout(fileLayout);

    modeTabs = new QTabWidget(this);
    auto makeTable = [](const QStringList &headers, QWidget *parent) {
        auto *table = new QTableWidget(parent);
        table->setColumnCount(headers.size());
        table->setHorizontalHeaderLabels(headers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setStretchLastSection(true);
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        if (headers.size() > 1)
            table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        return table;
    };

    auto *bootPage = new QWidget(modeTabs);
    auto *bootLayout = new QVBoxLayout(bootPage);
    bootLayout->setContentsMargins(0, 8, 0, 0);
    auto *bootSplitter = new QSplitter(bootPage);
    bootTree = new QTreeWidget(bootSplitter);
    bootTree->setHeaderLabel("Boot objects");
    bootTree->setMinimumWidth(260);
    bootTree->setContextMenuPolicy(Qt::CustomContextMenu);
    bootTable = makeTable({"BCDScribe field", "Windows setting", "Stored data"}, bootSplitter);
    bootTable->setContextMenuPolicy(Qt::CustomContextMenu);
    bootSplitter->addWidget(bootTree);
    bootSplitter->addWidget(bootTable);
    bootSplitter->setStretchFactor(0, 1);
    bootSplitter->setStretchFactor(1, 3);
    bootLayout->addWidget(bootSplitter);
    modeTabs->addTab(bootPage, "BCD Professional Mode");

    auto *referencePage = new QWidget(modeTabs);
    auto *referenceLayout = new QVBoxLayout(referencePage);
    referenceLayout->setContentsMargins(0, 8, 0, 0);
    auto *referenceSplitter = new QSplitter(referencePage);
    auto *commandList = new QListWidget(referenceSplitter);
    auto *commandDetails = new QTextBrowser(referenceSplitter);
    commandDetails->setOpenExternalLinks(true);
    const QList<QPair<QString, QString>> referenceItems = {
        {"/?", "Displays Windows BCD command help. Use <code>bcdedit /? command</code> for command-specific help."},
        {"/createstore", "Creates an empty BCD store. The new store is not the active system store."},
        {"/export", "Exports the system store to a backup file."},
        {"/import", "Restores a previously exported system store. Existing entries are replaced."},
        {"/store", "Selects the BCD store a command operates on."},
        {"/sysstore", "Sets the system store device on EFI systems; this selection is temporary."},
        {"/copy", "Creates a copy of an existing boot entry."},
        {"/create", "Creates a boot entry. Application, inherit, or device type may be required."},
        {"/delete", "Deletes a boot entry or an element, depending on the command form."},
        {"/mirror", "Creates a mirror of entries in the store."},
        {"/deletevalue", "Removes a named element from a boot entry."},
        {"/set", "Sets an element value on a boot entry."},
        {"/bootsequence", "Sets the one-time boot order used for the next startup."},
        {"/badmemoryaccess", "Enables or disables application access to the bad memory list."},
        {"/default", "Selects the default boot entry."},
        {"/displayorder", "Sets the order shown in the boot menu."},
        {"/timeout", "Sets how many seconds the boot manager waits before choosing the default."},
        {"/toolsdisplayorder", "Sets the order of entries in the boot manager Tools menu."},
        {"/enum", "Lists entries in a store. /v displays full identifiers."},
        {"/bootdebug", "Enables or disables boot debugging for a boot application."},
        {"/debug", "Enables or disables kernel debugging for an operating system entry."},
        {"/dbgsettings", "Displays or configures global debugger settings."},
        {"/ems", "Enables or disables Emergency Management Services for an operating system entry."},
        {"/emssettings", "Configures global Emergency Management Services settings."},
        {"/event", "Enables or disables remote event logging for an operating system entry."},
        {"/eventsettings", "Configures global remote event logging settings."},
        {"/hypervisorsettings", "Displays or configures hypervisor debugger settings."},
        {"Edit boot options", "Common tasks include changing boot parameters, adding entries, choosing the default entry, setting the menu timeout, and changing a boot entry's friendly description."}
    };
    for (const auto &entry : referenceItems) {
        auto *item = new QListWidgetItem(entry.first, commandList);
        item->setData(Qt::UserRole, entry.second);
    }
    connect(commandList, &QListWidget::currentItemChanged, this,
            [commandDetails](QListWidgetItem *current, QListWidgetItem *) {
                commandDetails->setHtml(current
                    ? QStringLiteral("<h2>%1</h2><p>%2</p><p><b>Platform note:</b> This is the BCDScribe command reference. The Linux application edits offline BCD stores and does not run the Windows bcdedit.exe program.</p>")
                        .arg(current->text().toHtmlEscaped(), current->data(Qt::UserRole).toString())
                    : QString());
            });
    referenceSplitter->addWidget(commandList);
    referenceSplitter->addWidget(commandDetails);
    referenceSplitter->setStretchFactor(0, 1);
    referenceSplitter->setStretchFactor(1, 2);
    referenceLayout->addWidget(referenceSplitter);
    modeTabs->addTab(referencePage, "BCDScribe reference");
    setupHotkeysTab();
    setupThemeTab();

    auto *aboutPage = new QWidget(modeTabs);
    auto *aboutLayout = new QVBoxLayout(aboutPage);
    aboutLayout->setContentsMargins(0, 8, 0, 0);
    auto *aboutText = new QTextBrowser(aboutPage);
    aboutText->setOpenExternalLinks(true);
    const QString repositorySlug = QStringLiteral(BCDSCRIBE_GITHUB_REPOSITORY);
    const QString repositoryUrl = QStringLiteral("https://github.com/%1").arg(repositorySlug);
    const QString forkNotice = repositorySlug.compare(
        QStringLiteral("UsefulVideos/BCDScribe"), Qt::CaseInsensitive) == 0
        ? QString()
        : QStringLiteral("<p>This build uses the <b>%1</b> fork of "
                         "<a href=\"https://github.com/UsefulVideos/BCDScribe\">UsefulVideos/BCDScribe</a>. "
                         "The Releases link below lists releases from this fork.</p>")
              .arg(repositorySlug.toHtmlEscaped());
    aboutText->setHtml(QStringLiteral(
        "<h2>BCDScribe</h2>"
        "<p>Linux desktop editor for offline Windows Boot Configuration Data stores.</p>"
        "<p><a href=\"%1\">Project repository</a>"
        " &middot; <a href=\"%1/releases\">Releases</a></p>%2"
        "<p>BCD option aliases are cross-referenced with the "
        "<a href=\"https://github.com/LinusGates/linusgates/blob/dev/bcdnodes.json\">bcdnodes catalogue</a>.</p>")
        .arg(repositoryUrl.toHtmlEscaped(), forkNotice));
    aboutLayout->addWidget(aboutText);
    modeTabs->addTab(aboutPage, "About");
    mainLayout->addWidget(modeTabs, 1);

    statusLabel = new QLabel("Open a BCD store to view boot objects and settings.", this);
    mainLayout->addWidget(statusLabel);

    setCentralWidget(centralWidget);
    resize(1120, 720);
    setWindowTitle("BCDScribe - BCD Store Editor");

    connect(openButton, &QPushButton::clicked, this, &MainWindow::openBcdFile);
    connect(pathComboBox->lineEdit(), &QLineEdit::returnPressed, this, &MainWindow::openBcdPath);
    connect(saveButton, &QPushButton::clicked, this, &MainWindow::saveBcdFileAs);
    connect(createStoreButton, &QPushButton::clicked, this, &MainWindow::createBcdStore);
    connect(bootTree, &QTreeWidget::currentItemChanged, this, &MainWindow::showBootObjectValues);
        connect(bootTree, &QTreeWidget::customContextMenuRequested,
            this, &MainWindow::showBootTreeContextMenu);
        connect(bootTable, &QTableWidget::customContextMenuRequested,
            this, &MainWindow::showBootTableContextMenu);
        for (const QKeySequence &sequence : {QKeySequence(Qt::Key_Menu),
                                             QKeySequence(Qt::SHIFT | Qt::Key_F10)}) {
            auto *treeShortcut = new QShortcut(sequence, bootTree);
            treeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(treeShortcut, &QShortcut::activated, this, [this]() {
                QTreeWidgetItem *current = bootTree->currentItem();
                if (!current)
                    return;
                const QRect rect = bootTree->visualItemRect(current);
                showBootTreeContextMenu(rect.center());
            });

            auto *tableShortcut = new QShortcut(sequence, bootTable);
            tableShortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(tableShortcut, &QShortcut::activated, this, [this]() {
                const int row = bootTable->currentRow();
                if (row < 0)
                    return;
                const QRect rect = bootTable->visualRect(bootTable->model()->index(row, 0));
                showBootTableContextMenu(rect.center());
            });
        }
    connect(modeTabs, &QTabWidget::currentChanged, this, [this](int) { updateActions(); });
    connect(bootTable, &QTableWidget::currentCellChanged, this,
            [this](int, int, int, int) { updateActions(); });
    connect(bootTable, &QTableWidget::cellDoubleClicked, this,
            [this](int, int) { editSelectedValue(); });
    updateActions();
    applyHotkeys(false);
}

void MainWindow::setupThemeTab() {
    auto *page = new QWidget(modeTabs);
    auto *layout = new QVBoxLayout(page);
    auto *form = new QFormLayout();
    auto *description = new QLabel(
        QStringLiteral("By default, BCDScribe follows the desktop theme and Qt platform style. "
                       "The default is the distro's theme, including when launched with administrator privileges."),
        page);
    description->setWordWrap(true);
    layout->addWidget(description);

    themeStyleCombo = new QComboBox(page);
    themeStyleCombo->addItem(QStringLiteral("Distro default"), QString());
    QStringList styles = QStyleFactory::keys();
    styles.sort(Qt::CaseInsensitive);
    for (const QString &style : styles)
        themeStyleCombo->addItem(style, style);

    themeColorCombo = new QComboBox(page);
    themeColorCombo->addItem(QStringLiteral("System / distro default"),
                             QStringLiteral("system"));
    themeColorCombo->addItem(QStringLiteral("Light"), QStringLiteral("light"));
    themeColorCombo->addItem(QStringLiteral("Dark"), QStringLiteral("dark"));
    form->addRow(QStringLiteral("Widget style:"), themeStyleCombo);
    form->addRow(QStringLiteral("Color scheme:"), themeColorCombo);
    layout->addLayout(form);

    auto *buttons = new QHBoxLayout();
    auto *applyButton = new QPushButton(QStringLiteral("Apply theme"), page);
    auto *resetButton = new QPushButton(QStringLiteral("Use distro default"), page);
    buttons->addWidget(applyButton);
    buttons->addWidget(resetButton);
    buttons->addStretch();
    layout->addLayout(buttons);
    layout->addStretch();
    modeTabs->addTab(page, QStringLiteral("Theme"));

    QSettings settings(QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"));
    const QString savedStyle = settings.value(
        QStringLiteral("theme/widgetStyle")).toString();
    int styleIndex = themeStyleCombo->findData(savedStyle);
    if (styleIndex < 0)
        styleIndex = 0;
    themeStyleCombo->setCurrentIndex(styleIndex);
    const QString savedScheme = settings.value(
        QStringLiteral("theme/colorScheme"), QStringLiteral("system")).toString();
    int schemeIndex = themeColorCombo->findData(savedScheme);
    if (schemeIndex < 0)
        schemeIndex = 0;
    themeColorCombo->setCurrentIndex(schemeIndex);
    if (!savedStyle.isEmpty() || savedScheme != QStringLiteral("system"))
        applyTheme(false);

    connect(applyButton, &QPushButton::clicked, this, [this]() {
        if (applyTheme(true))
            statusLabel->setText(QStringLiteral("Theme settings saved."));
    });
    connect(resetButton, &QPushButton::clicked, this, [this]() {
        themeStyleCombo->setCurrentIndex(0);
        themeColorCombo->setCurrentIndex(0);
        if (applyTheme(true))
            statusLabel->setText(QStringLiteral("Using the distro's default theme."));
    });
}

bool MainWindow::applyTheme(bool saveSettings) {
    const QString styleName = themeStyleCombo->currentData().toString();
    if (styleName.isEmpty()) {
        if (!systemStyleName.isEmpty()) {
            QStyle *style = QStyleFactory::create(systemStyleName);
            if (!style) {
                QMessageBox::warning(
                    this, QStringLiteral("Theme unavailable"),
                    QStringLiteral("Could not restore the system widget style '%1'.")
                        .arg(systemStyleName));
                return false;
            }
            QApplication::setStyle(style);
        }
    } else {
        QStyle *style = QStyleFactory::create(styleName);
        if (!style) {
            QMessageBox::warning(
                this, QStringLiteral("Theme unavailable"),
                QStringLiteral("The Qt widget style '%1' is not available.")
                    .arg(styleName));
            return false;
        }
        QApplication::setStyle(style);
    }

    const QString colorScheme = themeColorCombo->currentData().toString();
    QPalette palette = systemPalette;
    if (colorScheme != QStringLiteral("system")) {
        if (colorScheme == QStringLiteral("dark")) {
            palette.setColor(QPalette::Window, QColor(35, 38, 41));
            palette.setColor(QPalette::WindowText, QColor(239, 240, 241));
            palette.setColor(QPalette::Base, QColor(27, 30, 32));
            palette.setColor(QPalette::AlternateBase, QColor(42, 46, 50));
            palette.setColor(QPalette::ToolTipBase, QColor(49, 54, 59));
            palette.setColor(QPalette::ToolTipText, QColor(239, 240, 241));
            palette.setColor(QPalette::Text, QColor(239, 240, 241));
            palette.setColor(QPalette::Button, QColor(49, 54, 59));
            palette.setColor(QPalette::ButtonText, QColor(239, 240, 241));
            palette.setColor(QPalette::BrightText, QColor(255, 0, 0));
        } else {
            palette.setColor(QPalette::Window, QColor(239, 240, 241));
            palette.setColor(QPalette::WindowText, QColor(35, 38, 41));
            palette.setColor(QPalette::Base, QColor(255, 255, 255));
            palette.setColor(QPalette::AlternateBase, QColor(247, 247, 247));
            palette.setColor(QPalette::ToolTipBase, QColor(255, 255, 220));
            palette.setColor(QPalette::ToolTipText, QColor(35, 38, 41));
            palette.setColor(QPalette::Text, QColor(35, 38, 41));
            palette.setColor(QPalette::Button, QColor(239, 240, 241));
            palette.setColor(QPalette::ButtonText, QColor(35, 38, 41));
            palette.setColor(QPalette::BrightText, QColor(255, 0, 0));
        }
    }
    const QColor accent = desktopAccentColor(systemPalette);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText,
                     accent.lightness() < 140 ? QColor(Qt::white) : QColor(Qt::black));
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    palette.setColor(QPalette::Accent, accent);
#endif
    QApplication::setPalette(palette);

    if (saveSettings) {
        QSettings settings(QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"));
        settings.setValue(QStringLiteral("theme/widgetStyle"), styleName);
        settings.setValue(QStringLiteral("theme/colorScheme"), colorScheme);
        settings.sync();
        if (settings.status() != QSettings::NoError ||
            !preserveUserConfigOwnership(settings.fileName())) {
            QMessageBox::warning(
                this, QStringLiteral("Theme settings not saved"),
                QStringLiteral("The theme is applied, but its settings could not be saved to the user configuration."));
            return false;
        }
    }
    updateThemeIndicator();
    return true;
}

void MainWindow::setupHotkeysTab() {
    auto *page = new QWidget(modeTabs);
    auto *layout = new QVBoxLayout(page);
    auto *form = new QFormLayout();
    QSettings settings(QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"));
    for (const HotkeySpec &spec : hotkey_specs()) {
        const QString id = QString::fromLatin1(spec.id);
        const QString defaultSequence = QString::fromLatin1(spec.defaultSequence);
        const QString sequence = settings.value(
            QStringLiteral("hotkeys/%1").arg(id), defaultSequence).toString();
        hotkeys.insert(id, sequence);
        auto *editor = new QKeySequenceEdit(
            QKeySequence::fromString(sequence, QKeySequence::PortableText), page);
        hotkeyEditors.insert(id, editor);
        form->addRow(QString::fromLatin1(spec.label), editor);
    }
    layout->addLayout(form);

    auto *buttons = new QHBoxLayout();
    auto *applyButton = new QPushButton("Apply shortcuts", page);
    auto *resetButton = new QPushButton("Reset defaults", page);
    buttons->addWidget(applyButton);
    buttons->addWidget(resetButton);
    buttons->addStretch();
    layout->addLayout(buttons);
    layout->addStretch();
    modeTabs->addTab(page, "Hotkeys");

    connect(applyButton, &QPushButton::clicked, this, [this]() {
        if (applyHotkeys(true))
            statusLabel->setText("Keyboard shortcuts saved.");
    });
    connect(resetButton, &QPushButton::clicked, this, [this]() {
        for (const HotkeySpec &spec : hotkey_specs()) {
            const QString id = QString::fromLatin1(spec.id);
            hotkeyEditors.value(id)->setKeySequence(
                QKeySequence::fromString(QString::fromLatin1(spec.defaultSequence),
                                         QKeySequence::PortableText));
        }
        if (applyHotkeys(true))
            statusLabel->setText("Default keyboard shortcuts restored.");
    });
}

QKeySequence MainWindow::hotkeySequence(const QString &id) const {
    return QKeySequence::fromString(hotkeys.value(id), QKeySequence::PortableText);
}

bool MainWindow::applyHotkeys(bool saveSettings) {
    QHash<QString, QString> proposed;
    QHash<QString, QString> ownerByShortcut;
    for (const HotkeySpec &spec : hotkey_specs()) {
        const QString id = QString::fromLatin1(spec.id);
        const QString sequence = hotkeyEditors.value(id)->keySequence()
            .toString(QKeySequence::PortableText);
        if (!sequence.isEmpty()) {
            const QString scopedSequence = QStringLiteral("%1:%2")
                .arg(QString::fromLatin1(spec.scope), sequence);
            if (ownerByShortcut.contains(scopedSequence)) {
                QMessageBox::warning(this, "Shortcut already assigned",
                                     QStringLiteral("%1 and %2 use the same shortcut in this context.")
                                         .arg(ownerByShortcut.value(scopedSequence),
                                              QString::fromLatin1(spec.label)));
                return false;
            }
            ownerByShortcut.insert(scopedSequence, QString::fromLatin1(spec.label));
        }
        proposed.insert(id, sequence);
    }

    hotkeys = proposed;
    if (saveSettings) {
        QSettings settings(QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"));
        for (auto sequence = hotkeys.cbegin(); sequence != hotkeys.cend(); ++sequence)
            settings.setValue(QStringLiteral("hotkeys/%1").arg(sequence.key()), sequence.value());
    }

    qDeleteAll(hotkeyShortcuts);
    hotkeyShortcuts.clear();
    const auto addShortcut = [this](const QString &id, QWidget *contextWidget,
                                    Qt::ShortcutContext context, auto callback) {
        const QKeySequence sequence = hotkeySequence(id);
        if (sequence.isEmpty())
            return;
        auto *shortcut = new QShortcut(sequence, contextWidget);
        shortcut->setContext(context);
        connect(shortcut, &QShortcut::activated, this, callback);
        hotkeyShortcuts.append(shortcut);
    };

    addShortcut(QStringLiteral("openStore"), this, Qt::WindowShortcut,
                [this]() { openBcdFile(); });
    addShortcut(QStringLiteral("saveStore"), this, Qt::WindowShortcut,
                [this]() { saveBcdFileAs(); });
    addShortcut(QStringLiteral("createStore"), this, Qt::WindowShortcut,
                [this]() { createBcdStore(); });
    addShortcut(QStringLiteral("createEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { createBootEntry(); });
    addShortcut(QStringLiteral("setDefaultEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { setSelectedAsDefaultEntry(); });
    addShortcut(QStringLiteral("copyIdentifier"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() {
                    if (QTreeWidgetItem *item = bootTree->currentItem())
                        QGuiApplication::clipboard()->setText(item->data(0, Qt::UserRole + 1).toString());
                });
    addShortcut(QStringLiteral("copyEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { copySelectedBootEntry(); });
    addShortcut(QStringLiteral("cutEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { cutSelectedBootEntry(); });
    addShortcut(QStringLiteral("pasteEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { pasteBootEntry(); });
    addShortcut(QStringLiteral("deleteEntry"), bootTree, Qt::WidgetWithChildrenShortcut,
                [this]() { deleteSelectedBootEntry(); });
    addShortcut(QStringLiteral("newField"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() { createNewField(); });
    addShortcut(QStringLiteral("copyField"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() {
                    const int row = bootTable->currentRow();
                    if (row >= 0 && bootTable->item(row, 0))
                        QGuiApplication::clipboard()->setText(bootTable->item(row, 0)->text());
                });
    addShortcut(QStringLiteral("copyValue"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() {
                    const int row = bootTable->currentRow();
                    if (row >= 0 && bootTable->item(row, 2))
                        QGuiApplication::clipboard()->setText(bootTable->item(row, 2)->text());
                });
    addShortcut(QStringLiteral("editValue"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() { editSelectedValue(); });
    addShortcut(QStringLiteral("copyElement"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() {
                    const int row = bootTable->currentRow();
                    if (row < 0 || !bootTable->item(row, 0))
                        return;
                    const hive_node_h element = static_cast<hive_node_h>(
                        bootTable->item(row, 0)->data(Qt::UserRole + 1).toULongLong());
                    hasElementClipboard = element && captureNode(element, elementClipboard);
                });
    addShortcut(QStringLiteral("cutElement"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() { cutSelectedElement(); });
    addShortcut(QStringLiteral("pasteElement"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() { pasteElement(); });
    addShortcut(QStringLiteral("deleteElement"), bootTable, Qt::WidgetWithChildrenShortcut,
                [this]() { deleteSelectedElement(); });
    return true;
}

void MainWindow::openBcdFile() {
    if (!confirmDiscardChanges())
        return;

    const QString filePath = QFileDialog::getOpenFileName(
        this, "Open Windows BCD Store", QDir::homePath(), "BCD stores and registry hives (*)");
    if (!filePath.isEmpty())
        loadBcdFile(filePath);
}

void MainWindow::openBcdPath() {
    const QString filePath = pathComboBox->currentText().trimmed();
    if (filePath.isEmpty())
        return;
    if (!confirmDiscardChanges())
        return;
    loadBcdFile(filePath);
}

void MainWindow::createBcdStore() {
    if (!confirmDiscardChanges())
        return;

    const QString outputPath = QFileDialog::getSaveFileName(
        this, "Create BCD Store", QDir::home().filePath(QStringLiteral("BCD")),
        "BCD stores and registry hives (*)");
    if (outputPath.isEmpty())
        return;
    if (QFileInfo::exists(outputPath)) {
        QMessageBox::warning(this, "File already exists",
                             "Choose a new file name. Creating a BCD store will not overwrite an existing file.");
        return;
    }

    QFile seedResource(QStringLiteral(":/templates/minimal-hive.qcompress.b64"));
    if (!seedResource.open(QIODevice::ReadOnly)) {
        QMessageBox::critical(this, "Create failed", "The embedded registry-hive template is unavailable.");
        return;
    }
    const QByteArray compressedSeed = QByteArray::fromBase64(seedResource.readAll().trimmed());
    const QByteArray seed = qUncompress(compressedSeed);
    if (seed.isEmpty()) {
        QMessageBox::critical(this, "Create failed", "The embedded registry-hive template is invalid.");
        return;
    }

    QTemporaryFile temporaryHive(QDir::temp().filePath(QStringLiteral("BCDScribe-hive-XXXXXX")));
    if (!temporaryHive.open() || temporaryHive.write(seed) != seed.size() || !temporaryHive.flush()) {
        QMessageBox::critical(this, "Create failed", "Could not prepare the registry-hive template.");
        return;
    }
    const QByteArray temporaryPath = temporaryHive.fileName().toUtf8();
    temporaryHive.close();

    hive_h *newHive = hivex_open(temporaryPath.constData(), HIVEX_OPEN_WRITE);
    if (!newHive) {
        QMessageBox::critical(this, "Create failed", "libhivex could not open the registry-hive template.");
        return;
    }

    const hive_node_h root = hivex_root(newHive);
    const hive_node_h objects = root ? hivex_node_add_child(newHive, root, "Objects") : 0;
    const hive_node_h bootManager = objects
        ? hivex_node_add_child(newHive, objects, "{9dea862c-5cdd-4e70-acc1-f32b344d4795}") : 0;
    const hive_node_h description = bootManager
        ? hivex_node_add_child(newHive, bootManager, "Description") : 0;
    const hive_node_h elements = bootManager
        ? hivex_node_add_child(newHive, bootManager, "Elements") : 0;
    if (!root || !objects || !bootManager || !description || !elements) {
        hivex_close(newHive);
        QMessageBox::critical(this, "Create failed", "Could not initialize the BCD store structure.");
        return;
    }

    QByteArray typeKey = QByteArrayLiteral("Type");
    QByteArray typeData(4, '\0');
    const quint32 bootManagerType = 0x10100002u;
    for (int index = 0; index < 4; ++index)
        typeData[index] = static_cast<char>((bootManagerType >> (index * 8)) & 0xff);
    hive_set_value typeValue = {typeKey.data(), hive_t_REG_DWORD,
                                static_cast<size_t>(typeData.size()), typeData.data()};

    const hive_node_h timeoutElement = hivex_node_add_child(newHive, elements, "25000004");
    QByteArray elementKey = QByteArrayLiteral("Element");
    QByteArray timeoutData(8, '\0');
    timeoutData[0] = 30;
    hive_set_value timeoutValue = {elementKey.data(), hive_t_REG_BINARY,
                                   static_cast<size_t>(timeoutData.size()), timeoutData.data()};
    if (!timeoutElement || hivex_node_set_value(newHive, description, &typeValue, 0) == -1 ||
        hivex_node_set_value(newHive, timeoutElement, &timeoutValue, 0) == -1) {
        hivex_close(newHive);
        QMessageBox::critical(this, "Create failed", "Could not initialize the BCD Boot Manager settings.");
        return;
    }

    const QByteArray encodedOutputPath = QFileInfo(outputPath).absoluteFilePath().toUtf8();
    if (hivex_commit(newHive, encodedOutputPath.constData(), 0) == -1) {
        hivex_close(newHive);
        QFile::remove(outputPath);
        QMessageBox::critical(this, "Create failed", "libhivex could not write the new BCD store.");
        return;
    }
    hivex_close(newHive);

    if (loadBcdFile(outputPath)) {
        statusLabel->setText(QStringLiteral("Created a new empty BCD store: %1. Add a boot entry before using it.")
                                 .arg(outputPath));
        updateActions();
    }
}

bool MainWindow::loadBcdFile(const QString &filePath) {
    hive_h *newHive = hivex_open(filePath.toUtf8().constData(), HIVEX_OPEN_WRITE);
    if (!newHive) {
        QMessageBox::critical(this, "Open failed",
                              "Could not open this file as a BCD/registry hive.");
        return false;
    }

    const hive_node_h root = hivex_root(newHive);
    if (!root) {
        hivex_close(newHive);
        QMessageBox::critical(this, "Open failed", "The hive has no root node.");
        return false;
    }

    if (hive)
        hivex_close(hive);
    hive = newHive;
    hivePath = QFileInfo(filePath).absoluteFilePath();
    setWindowTitle(QStringLiteral("BCDScribe - BCD Store Editor - %1").arg(hivePath));
    modified = false;
    refreshPartitionMounts();
    pathComboBox->setEditText(hivePath);
    const int oldIndex = pathComboBox->findText(hivePath);
    if (oldIndex >= 0)
        pathComboBox->removeItem(oldIndex);
    pathComboBox->insertItem(0, hivePath);
    while (pathComboBox->count() > 12)
        pathComboBox->removeItem(pathComboBox->count() - 1);
    QSettings(QStringLiteral("BCDScribe"), QStringLiteral("BCDScribe"))
        .setValue(QStringLiteral("recentBcdStores"), [&]() {
            QStringList paths;
            for (int index = 0; index < pathComboBox->count(); ++index)
                paths.append(pathComboBox->itemText(index));
            return paths;
        }());
    bootTree->clear();
    bootTable->setRowCount(0);
    populateBootObjects(root);
    modeTabs->setCurrentIndex(0);
    statusLabel->setText("Store loaded. Select a boot object to inspect its BCD settings.");
    updateActions();
    return true;
}

void MainWindow::refreshPartitionMounts() {
    partitionMounts.clear();

    QProcess process;
    process.start(QStringLiteral("lsblk"), {
        QStringLiteral("--json"),
        QStringLiteral("--fs"),
        QStringLiteral("--output"),
        QStringLiteral("PATH,FSTYPE,UUID,PARTUUID,MOUNTPOINTS,LABEL,TYPE")
    });
    if (!process.waitForFinished(3000) || process.exitStatus() != QProcess::NormalExit ||
        process.exitCode() != 0)
        return;

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(process.readAllStandardOutput(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return;

    const auto toBcdGuidBytes = [](const QString &partUuid) {
        const QUuid uuid(partUuid);
        const QByteArray rfcBytes = uuid.toRfc4122();
        QByteArray bcdBytes;
        if (rfcBytes.size() != 16)
            return bcdBytes;

        bcdBytes.append(rfcBytes.at(3));
        bcdBytes.append(rfcBytes.at(2));
        bcdBytes.append(rfcBytes.at(1));
        bcdBytes.append(rfcBytes.at(0));
        bcdBytes.append(rfcBytes.at(5));
        bcdBytes.append(rfcBytes.at(4));
        bcdBytes.append(rfcBytes.at(7));
        bcdBytes.append(rfcBytes.at(6));
        bcdBytes.append(rfcBytes.mid(8));
        return bcdBytes;
    };

    std::function<void(const QJsonObject &)> addDeviceAndChildren;
    addDeviceAndChildren = [this, &addDeviceAndChildren, &toBcdGuidBytes](const QJsonObject &device) {
        const QString partUuid = device.value(QStringLiteral("partuuid")).toString();
        const QByteArray bcdGuidBytes = toBcdGuidBytes(partUuid);
        if (!bcdGuidBytes.isEmpty()) {
            QStringList mountpoints;
            const QJsonValue mountsValue = device.value(QStringLiteral("mountpoints"));
            if (mountsValue.isArray()) {
                for (const QJsonValue &mount : mountsValue.toArray()) {
                    const QString mountpoint = mount.toString();
                    if (!mountpoint.isEmpty() && mountpoint != QStringLiteral("[SWAP]"))
                        mountpoints.append(mountpoint);
                }
            } else if (mountsValue.isString() && !mountsValue.toString().isEmpty()) {
                mountpoints.append(mountsValue.toString());
            }

            PartitionMountLocation location;
            location.mountPoints = mountpoints;
            location.devicePath = device.value(QStringLiteral("path")).toString();
            location.type = device.value(QStringLiteral("type")).toString();
            partitionMounts.insert(bcdGuidBytes, location);
        }

        const QJsonValue childrenValue = device.value(QStringLiteral("children"));
        if (childrenValue.isArray()) {
            for (const QJsonValue &child : childrenValue.toArray()) {
                if (child.isObject())
                    addDeviceAndChildren(child.toObject());
            }
        }
    };

    const QJsonArray devices = document.object().value(QStringLiteral("blockdevices")).toArray();
    for (const QJsonValue &device : devices) {
        if (device.isObject())
            addDeviceAndChildren(device.toObject());
    }
}

QString MainWindow::PartitionMountLocation::displayText() const {
    const QString mountText = mountPoints.isEmpty()
        ? QStringLiteral("Not mounted") : mountPoints.join(QStringLiteral(", "));
    return QStringLiteral("%1 (%2)").arg(mountText, devicePath);
}

int MainWindow::PartitionMountLocation::matchPriority() const {
    return (type.compare(QStringLiteral("part"), Qt::CaseInsensitive) == 0 ? 2 : 0) +
        (mountPoints.isEmpty() ? 0 : 1);
}

QString MainWindow::deviceValueText(hive_value_h value) const {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData)
        return QStringLiteral("(empty device descriptor)");

    const QByteArray bytes(rawData, static_cast<int>(length));
    free(rawData);
    const PartitionMountLocation *bestMatch = nullptr;
    int bestPriority = -1;
    for (auto mount = partitionMounts.cbegin(); mount != partitionMounts.cend(); ++mount) {
        if (mount.key().isEmpty() || !bytes.contains(mount.key()))
            continue;
        const int priority = mount->matchPriority();
        if (priority > bestPriority) {
            bestMatch = &mount.value();
            bestPriority = priority;
        }
    }
    if (bestMatch)
        return QStringLiteral("Mount point: %1 | Linux device: %2")
            .arg(bestMatch->mountPoints.isEmpty()
                     ? QStringLiteral("Not mounted")
                     : bestMatch->mountPoints.join(QStringLiteral(", ")),
                 bestMatch->devicePath);

    return QStringLiteral("No matching Linux partition (BCD device data: %1)")
        .arg(QString::fromLatin1(bytes.toHex(' ')));
}

hive_node_h MainWindow::findChildNode(hive_node_h parent, const QString &name) const {
    hive_node_h *children = hivex_node_children(hive, parent);
    if (!children)
        return 0;

    hive_node_h found = 0;
    for (hive_node_h *child = children; *child != 0; ++child) {
        char *rawName = hivex_node_name(hive, *child);
        const QString childName = rawName ? QString::fromUtf8(rawName) : QString();
        free(rawName);
        if (childName.compare(name, Qt::CaseInsensitive) == 0) {
            found = *child;
            break;
        }
    }
    free(children);
    return found;
}

void MainWindow::populateBootObjects(hive_node_h root) {
    const hive_node_h objects = findChildNode(root, QStringLiteral("Objects"));
    if (!objects) {
        statusLabel->setText("No BCD Objects key found in this store.");
        return;
    }

    hive_node_h *objectNodes = hivex_node_children(hive, objects);
    if (!objectNodes)
        return;

    auto *storeGroup = new QTreeWidgetItem(bootTree);
    storeGroup->setText(0, QStringLiteral("BCD Store"));

    QHash<QString, QTreeWidgetItem *> groups;
    groups.insert(QStringLiteral("BCD Store"), storeGroup);
    const QStringList sectionNames = {
        QStringLiteral("Application objects"),
        QStringLiteral("Windows resume objects"),
        QStringLiteral("Tools objects"),
        QStringLiteral("Inheritable objects"),
        QStringLiteral("Device objects")
    };
    for (const QString &sectionName : sectionNames) {
        auto *group = new QTreeWidgetItem(bootTree);
        group->setText(0, sectionName);
        groups.insert(sectionName, group);
    }

    const auto groupForType = [&groups, this](quint32 type) {
        QString groupName;
        if (type == 0x10100002u)
            groupName = QStringLiteral("BCD Store");
        else if (type == 0x10200003u)
            groupName = QStringLiteral("Application objects");
        else if (type == 0x10200004u)
            groupName = QStringLiteral("Windows resume objects");
        else if (type == 0x10200005u)
            groupName = QStringLiteral("Tools objects");
        else if ((type & 0xF0000000u) == 0x20000000u)
            groupName = QStringLiteral("Inheritable objects");
        else if ((type & 0xF0000000u) == 0x30000000u)
            groupName = QStringLiteral("Device objects");
        else
            groupName = QStringLiteral("Application objects");

        auto group = groups.value(groupName, nullptr);
        if (!group) {
            group = new QTreeWidgetItem(bootTree);
            group->setText(0, groupName);
            groups.insert(groupName, group);
        }
        return group;
    };

    int firmwareObjectsSkipped = 0;
    QTreeWidgetItem *firstEntry = nullptr;
    QTreeWidgetItem *defaultEntry = nullptr;
    QString defaultGuid;
    const hive_node_h bootManager = findChildNode(
        objects, QStringLiteral("{9dea862c-5cdd-4e70-acc1-f32b344d4795}"));
    const hive_node_h bootManagerElements = bootManager
        ? findChildNode(bootManager, QStringLiteral("Elements")) : 0;
    const hive_node_h defaultElement = bootManagerElements
        ? findChildNode(bootManagerElements, QStringLiteral("23000003")) : 0;
    const hive_value_h defaultValue = defaultElement
        ? hivex_node_get_value(hive, defaultElement, "Element") : 0;
    if (defaultValue)
        defaultGuid = bcd_reference_values(hive, defaultValue).value(0);

    for (hive_node_h *object = objectNodes; *object != 0; ++object) {
        const hive_node_h objectDescription = findChildNode(*object, QStringLiteral("Description"));
        const hive_value_h objectTypeValue = objectDescription
            ? hivex_node_get_value(hive, objectDescription, "Type") : 0;
        quint32 objectType = 0;
        if (objectTypeValue) {
            hive_type valueType;
            size_t valueLength = 0;
            if (hivex_value_type(hive, objectTypeValue, &valueType, &valueLength) == 0 &&
                valueType == hive_t_REG_DWORD && valueLength >= sizeof(quint32))
                objectType = static_cast<quint32>(hivex_value_dword(hive, objectTypeValue));
            if (objectType == 0x10100001u || objectType == 0x101fffffu) {
                ++firmwareObjectsSkipped;
                continue;
            }
        }

        char *rawGuid = hivex_node_name(hive, *object);
        const QString guid = rawGuid ? QString::fromUtf8(rawGuid) : QStringLiteral("(unknown ID)");
        free(rawGuid);

        QString normalizedGuid = guid;
        normalizedGuid.remove(QLatin1Char('{'));
        normalizedGuid.remove(QLatin1Char('}'));
        QString label = normalizedGuid.compare(
            QStringLiteral("9dea862c-5cdd-4e70-acc1-f32b344d4795"), Qt::CaseInsensitive) == 0
            ? QStringLiteral("Windows Boot Manager")
            : QStringLiteral("BCD object");

        const hive_node_h elements = findChildNode(*object, QStringLiteral("Elements"));
        const hive_node_h description = elements
            ? findChildNode(elements, QStringLiteral("12000004")) : 0;
        const hive_value_h descriptionValue = description
            ? hivex_node_get_value(hive, description, "Element") : 0;
        if (descriptionValue) {
            hive_type type;
            size_t length = 0;
            if (hivex_value_type(hive, descriptionValue, &type, &length) == 0 &&
                (type == hive_t_REG_SZ || type == hive_t_REG_EXPAND_SZ)) {
                char *text = hivex_value_string(hive, descriptionValue);
                if (text && *text)
                    label = QString::fromUtf8(text);
                free(text);
            }
        }

        if (normalizedGuid.compare(QStringLiteral("1afa9c49-16ab-4a5c-901b-212802da9460"),
                                   Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{resumeloadersettings}");
        else if (normalizedGuid.compare(QStringLiteral("6efb52bf-1766-41db-a6b3-0ee5eff72bd7"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{bootloadersettings}");
        else if (normalizedGuid.compare(QStringLiteral("7ff607e0-4395-11db-b0de-0800200c9a66"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{hypervisorsettings}");
        else if (normalizedGuid.compare(QStringLiteral("0ce4991b-e6b3-4b16-b23c-5e0d9250e5d9"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{emssettings}");
        else if (normalizedGuid.compare(QStringLiteral("4636856e-540f-4170-a130-a84776f4c654"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{dbgsettings}");
        else if (normalizedGuid.compare(QStringLiteral("5189b25c-5558-4bf2-bca4-289b11bd29e2"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{badmemory}");
        else if (normalizedGuid.compare(QStringLiteral("7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{globalsettings}");
        else if (normalizedGuid.compare(QStringLiteral("ae5534e0-a924-466c-b836-758539a3ee3a"),
                                        Qt::CaseInsensitive) == 0)
            label = QStringLiteral("{ramdiskoptions}");

        auto *item = new QTreeWidgetItem(groupForType(objectType));
        if (!firstEntry)
            firstEntry = item;
        item->setText(0, label);
        item->setToolTip(0, QStringLiteral("Boot entry ID: %1").arg(guid));
        item->setData(0, Qt::UserRole, QVariant::fromValue<qulonglong>(*object));
        item->setData(0, Qt::UserRole + 1, guid);
        if (!defaultGuid.isEmpty() && guid.compare(defaultGuid, Qt::CaseInsensitive) == 0) {
            QFont defaultFont = item->font(0);
            defaultFont.setBold(true);
            item->setFont(0, defaultFont);
            item->setToolTip(0, QStringLiteral("Default boot entry\nBoot entry ID: %1").arg(guid));
            defaultEntry = item;
        }
    }
    free(objectNodes);

    for (int index = 0; index < bootTree->topLevelItemCount(); ++index) {
        QTreeWidgetItem *group = bootTree->topLevelItem(index);
        group->setExpanded(true);
    }
    if (defaultEntry)
        bootTree->setCurrentItem(defaultEntry);
    else if (firstEntry)
        bootTree->setCurrentItem(firstEntry);
    else if (firmwareObjectsSkipped > 0)
        statusLabel->setText("No non-firmware boot entries found. UEFI firmware entries are hidden here.");
}

bool MainWindow::captureNode(hive_node_h node, HiveNodeSnapshot &snapshot) const {
    char *rawName = hivex_node_name(hive, node);
    if (!rawName)
        return false;
    snapshot.name = QString::fromUtf8(rawName);
    free(rawName);

    hive_value_h *values = hivex_node_values(hive, node);
    if (values) {
        for (hive_value_h *value = values; *value != 0; ++value) {
            HiveValueSnapshot valueSnapshot;
            char *rawKey = hivex_value_key(hive, *value);
            valueSnapshot.name = rawKey ? QString::fromUtf8(rawKey) : QString();
            free(rawKey);

            size_t length = 0;
            char *rawData = hivex_value_value(hive, *value, &valueSnapshot.type, &length);
            if (!rawData) {
                free(values);
                return false;
            }
            valueSnapshot.data = QByteArray(rawData, static_cast<int>(length));
            free(rawData);
            snapshot.values.append(valueSnapshot);
        }
        free(values);
    }

    hive_node_h *children = hivex_node_children(hive, node);
    if (children) {
        for (hive_node_h *child = children; *child != 0; ++child) {
            HiveNodeSnapshot childSnapshot;
            if (!captureNode(*child, childSnapshot)) {
                free(children);
                return false;
            }
            snapshot.children.append(childSnapshot);
        }
        free(children);
    }
    return true;
}

hive_node_h MainWindow::cloneNode(const HiveNodeSnapshot &snapshot, hive_node_h parent,
                                  const QString &overrideName) {
    const QString nodeName = overrideName.isEmpty() ? snapshot.name : overrideName;
    const QByteArray encodedName = nodeName.toUtf8();
    const hive_node_h node = hivex_node_add_child(hive, parent, encodedName.constData());
    if (!node)
        return 0;

    for (const HiveValueSnapshot &value : snapshot.values) {
        QByteArray key = value.name.toUtf8();
        hive_set_value setValue = {
            key.data(),
            value.type,
            static_cast<size_t>(value.data.size()),
            const_cast<char *>(value.data.constData())
        };
        if (hivex_node_set_value(hive, node, &setValue, 0) == -1) {
            hivex_node_delete_child(hive, node);
            return 0;
        }
    }

    for (const HiveNodeSnapshot &child : snapshot.children) {
        if (!cloneNode(child, node)) {
            hivex_node_delete_child(hive, node);
            return 0;
        }
    }
    return node;
}

void MainWindow::refreshBootTree(const QString &selectGuid) {
    bootTree->clear();
    bootTable->setRowCount(0);
    populateBootObjects(hivex_root(hive));
    if (!selectGuid.isEmpty()) {
        for (int groupIndex = 0; groupIndex < bootTree->topLevelItemCount(); ++groupIndex) {
            QTreeWidgetItem *group = bootTree->topLevelItem(groupIndex);
            for (int childIndex = 0; childIndex < group->childCount(); ++childIndex) {
                QTreeWidgetItem *entry = group->child(childIndex);
                if (entry->data(0, Qt::UserRole + 1).toString() == selectGuid) {
                    bootTree->setCurrentItem(entry);
                    return;
                }
            }
        }
    }
}

void MainWindow::showBootTreeContextMenu(const QPoint &position) {
    QTreeWidgetItem *item = bootTree->itemAt(position);
    if (item)
        bootTree->setCurrentItem(item);

    QMenu menu(this);
    const bool isObject = item && item->data(0, Qt::UserRole).toULongLong() != 0;
    const QString groupName = item && item->parent() ? item->parent()->text(0)
                                                      : (item ? item->text(0) : QString());
    QMenu *createMenu = nullptr;
    QAction *windowsLoaderAction = nullptr;
    QAction *ntldrAction = nullptr;
    QAction *grub4DosAction = nullptr;
    QAction *memoryDiagnosticAction = nullptr;
    QAction *wimRamdiskAction = nullptr;
    QAction *vhdAction = nullptr;
    if (!item || groupName == QStringLiteral("Application objects") ||
        groupName == QStringLiteral("Tools objects")) {
        createMenu = menu.addMenu("Create boot entry");
        windowsLoaderAction = createMenu->addAction("Windows OS loader...");
        windowsLoaderAction->setShortcut(hotkeySequence(QStringLiteral("createEntry")));
        ntldrAction = createMenu->addAction("NTLDR (legacy Windows)...");
        grub4DosAction = createMenu->addAction("GRUB4DOS (boot sector)...");
        memoryDiagnosticAction = createMenu->addAction("Windows Memory Diagnostic...");
        createMenu->addSeparator();
        wimRamdiskAction = createMenu->addAction("Windows PE (WIM/Ramdisk) template...");
        vhdAction = createMenu->addAction("Windows on VHD/VHDX template...");
    }

    QAction *setDefaultAction = nullptr;
    if (isObject && groupName == QStringLiteral("Application objects")) {
        setDefaultAction = menu.addAction("Set as default boot entry");
        setDefaultAction->setShortcut(hotkeySequence(QStringLiteral("setDefaultEntry")));
    }

    QAction *copyIdAction = nullptr;
    QAction *copyEntryAction = nullptr;
    QAction *cutEntryAction = nullptr;
    QAction *deleteEntryAction = nullptr;
    if (isObject) {
        if (!menu.isEmpty())
            menu.addSeparator();
        copyIdAction = menu.addAction("Copy identifier");
        copyIdAction->setShortcut(hotkeySequence(QStringLiteral("copyIdentifier")));
        copyEntryAction = menu.addAction("Copy entry");
        copyEntryAction->setShortcut(hotkeySequence(QStringLiteral("copyEntry")));
        cutEntryAction = menu.addAction("Cut entry");
        cutEntryAction->setShortcut(hotkeySequence(QStringLiteral("cutEntry")));
        menu.addSeparator();
        deleteEntryAction = menu.addAction("Delete entry...");
        deleteEntryAction->setShortcut(hotkeySequence(QStringLiteral("deleteEntry")));
    }

    QAction *pasteEntryAction = nullptr;
    if (hasObjectClipboard) {
        if (!menu.isEmpty())
            menu.addSeparator();
        pasteEntryAction = menu.addAction("Paste entry");
        pasteEntryAction->setShortcut(hotkeySequence(QStringLiteral("pasteEntry")));
    }
    if (menu.isEmpty())
        return;

    QAction *chosen = menu.exec(bootTree->viewport()->mapToGlobal(position));
    if (chosen == windowsLoaderAction)
        createBootEntry();
    else if (chosen == ntldrAction)
        createBootEntry(QStringLiteral("ntldr"));
    else if (chosen == grub4DosAction)
        createBootEntry(QStringLiteral("grub4dos"));
    else if (chosen == memoryDiagnosticAction)
        createBootEntry(QStringLiteral("memorydiagnostic"));
    else if (chosen == wimRamdiskAction)
        createBootEntry(QStringLiteral("wimramdisk"));
    else if (chosen == vhdAction)
        createBootEntry(QStringLiteral("vhd"));
    else if (chosen == setDefaultAction)
        setSelectedAsDefaultEntry();
    else if (chosen == copyIdAction && item)
        QGuiApplication::clipboard()->setText(item->data(0, Qt::UserRole + 1).toString());
    else if (chosen == copyEntryAction)
        copySelectedBootEntry();
    else if (chosen == cutEntryAction)
        cutSelectedBootEntry();
    else if (chosen == deleteEntryAction)
        deleteSelectedBootEntry();
    else if (chosen == pasteEntryAction)
        pasteBootEntry();
}

void MainWindow::setSelectedAsDefaultEntry() {
    QTreeWidgetItem *selected = bootTree->currentItem();
    if (!hive || !selected || !selected->parent() ||
        selected->parent()->text(0) != QStringLiteral("Application objects"))
        return;

    const QString guid = selected->data(0, Qt::UserRole + 1).toString();
    const QString entryName = selected->text(0);
    if (guid.isEmpty())
        return;

    const hive_node_h objects = findChildNode(hivex_root(hive), QStringLiteral("Objects"));
    const hive_node_h bootManager = objects
        ? findChildNode(objects, QStringLiteral("{9dea862c-5cdd-4e70-acc1-f32b344d4795}")) : 0;
    const hive_node_h elements = bootManager
        ? findChildNode(bootManager, QStringLiteral("Elements")) : 0;
    if (!bootManager || !elements) {
        QMessageBox::warning(this, "Cannot set default entry",
                             "This BCD store has no Windows Boot Manager object.");
        return;
    }

    hive_node_h defaultElement = findChildNode(elements, QStringLiteral("23000003"));
    const bool createdElement = defaultElement == 0;
    if (createdElement)
        defaultElement = hivex_node_add_child(hive, elements, "23000003");
    if (!defaultElement) {
        QMessageBox::critical(this, "Set default failed",
                              "Could not create the Boot Manager default element.");
        return;
    }

    QByteArray referenceData;
    for (const QChar character : guid) {
        const quint16 codeUnit = character.unicode();
        referenceData.append(static_cast<char>(codeUnit & 0xff));
        referenceData.append(static_cast<char>((codeUnit >> 8) & 0xff));
    }
    referenceData.append('\0');
    referenceData.append('\0');
    QByteArray valueName = QByteArrayLiteral("Element");
    hive_set_value defaultValue = {valueName.data(), hive_t_REG_BINARY,
                                   static_cast<size_t>(referenceData.size()), referenceData.data()};
    if (hivex_node_set_value(hive, defaultElement, &defaultValue, 0) == -1) {
        if (createdElement)
            hivex_node_delete_child(hive, defaultElement);
        QMessageBox::critical(this, "Set default failed",
                              "Could not update the Boot Manager default element.");
        return;
    }

    modified = true;
    refreshBootTree(guid);
    statusLabel->setText(QStringLiteral("'%1' is now the default boot entry. Unsaved changes.")
                             .arg(entryName));
    updateActions();
}

void MainWindow::showBootTableContextMenu(const QPoint &position) {
    const QModelIndex index = bootTable->indexAt(position);
    if (index.isValid())
        bootTable->setCurrentCell(index.row(), index.column());

    QMenu menu(this);
    QAction *newFieldAction = menu.addAction("New field...");
    newFieldAction->setShortcut(hotkeySequence(QStringLiteral("newField")));
    QAction *copyFieldAction = nullptr;
    QAction *copyValueAction = nullptr;
    const bool isValueRow = index.isValid() && bootTable->item(index.row(), 0) &&
        bootTable->item(index.row(), 0)->data(Qt::UserRole).toULongLong() != 0;
    if (index.isValid()) {
        copyFieldAction = menu.addAction("Copy field name");
        copyFieldAction->setShortcut(hotkeySequence(QStringLiteral("copyField")));
        copyValueAction = menu.addAction("Copy value");
        copyValueAction->setShortcut(hotkeySequence(QStringLiteral("copyValue")));
    }
    QAction *editAction = nullptr;
    QAction *copyElementAction = nullptr;
    QAction *cutElementAction = nullptr;
    QAction *deleteElementAction = nullptr;
    QAction *pasteElementAction = nullptr;
    if (isValueRow) {
        menu.addSeparator();
        editAction = menu.addAction("Edit...");
        editAction->setShortcut(hotkeySequence(QStringLiteral("editValue")));
        copyElementAction = menu.addAction("Copy element");
        copyElementAction->setShortcut(hotkeySequence(QStringLiteral("copyElement")));
        cutElementAction = menu.addAction("Cut element");
        cutElementAction->setShortcut(hotkeySequence(QStringLiteral("cutElement")));
        deleteElementAction = menu.addAction("Delete element...");
        deleteElementAction->setShortcut(hotkeySequence(QStringLiteral("deleteElement")));
    }
    if (hasElementClipboard) {
        menu.addSeparator();
        pasteElementAction = menu.addAction("Paste element");
        pasteElementAction->setShortcut(hotkeySequence(QStringLiteral("pasteElement")));
    }

    QAction *chosen = menu.exec(bootTable->viewport()->mapToGlobal(position));
    if (chosen == newFieldAction)
        createNewField();
    else if (copyFieldAction && chosen == copyFieldAction)
        QGuiApplication::clipboard()->setText(bootTable->item(index.row(), 0)->text());
    else if (copyValueAction && chosen == copyValueAction)
        QGuiApplication::clipboard()->setText(bootTable->item(index.row(), 2)->text());
    else if (editAction && chosen == editAction)
        editSelectedValue();
    else if (copyElementAction && chosen == copyElementAction) {
        const hive_node_h element = static_cast<hive_node_h>(
            bootTable->item(index.row(), 0)->data(Qt::UserRole + 1).toULongLong());
        hasElementClipboard = element && captureNode(element, elementClipboard);
    } else if (cutElementAction && chosen == cutElementAction)
        cutSelectedElement();
    else if (deleteElementAction && chosen == deleteElementAction)
        deleteSelectedElement();
    else if (pasteElementAction && chosen == pasteElementAction)
        pasteElement();
}

void MainWindow::createBootEntry() {
    createBootEntry(QStringLiteral("windows"));
}

void MainWindow::createBootEntry(const QString &templateId) {
    if (!hive)
        return;

    struct BootEntryTemplate {
        QString label;
        QString description;
        QString path;
        QString systemRoot;
        quint32 objectType;
        bool copyBootManagerDevice;
    };
    static const QHash<QString, BootEntryTemplate> templates = {
        {QStringLiteral("windows"), {
            QStringLiteral("Windows OS loader"), QStringLiteral("New Windows entry"),
            QString(), QString(), 0x10200003u, false}},
        {QStringLiteral("ntldr"), {
            QStringLiteral("NTLDR legacy loader"), QStringLiteral("Earlier version of Windows"),
            QStringLiteral("\\ntldr"), QString(), 0x10300000u, true}},
        {QStringLiteral("grub4dos"), {
            QStringLiteral("GRUB4DOS boot-sector loader"), QStringLiteral("GRUB4DOS"),
            QStringLiteral("\\grldr"), QString(), 0x10400000u, true}},
        {QStringLiteral("memorydiagnostic"), {
            QStringLiteral("Windows Memory Diagnostic"), QStringLiteral("Windows Memory Diagnostic"),
            QStringLiteral("\\boot\\memtest.exe"), QString(), 0x10200005u, true}},
        {QStringLiteral("wimramdisk"), {
            QStringLiteral("Windows PE (WIM/Ramdisk) template"), QStringLiteral("Windows PE (WIM/Ramdisk)"),
            QStringLiteral("\\Windows\\System32\\Boot\\winload.efi"),
            QStringLiteral("\\Windows"), 0x10200003u, false}},
        {QStringLiteral("vhd"), {
            QStringLiteral("Windows on VHD/VHDX template"), QStringLiteral("Windows on VHD/VHDX"),
            QStringLiteral("\\Windows\\System32\\winload.efi"),
            QStringLiteral("\\Windows"), 0x10200003u, false}}
    };
    const BootEntryTemplate entryTemplate = templates.value(templateId);
    if (entryTemplate.label.isEmpty())
        return;

    bool accepted = false;
    const QString description = QInputDialog::getText(
        this, QStringLiteral("Create %1").arg(entryTemplate.label), "Description:",
        QLineEdit::Normal, entryTemplate.description, &accepted).trimmed();
    if (!accepted || description.isEmpty())
        return;

    QByteArray vhdDeviceDescriptor;
    QByteArray ramdiskDeviceDescriptor;
    QString loaderPath = entryTemplate.path;
    QString systemRoot = entryTemplate.systemRoot;
    QString sdiPath;
    QString ramdiskOptionsGuid;
    if (templateId == QStringLiteral("vhd")) {
        QString error;
        const VhdSetupResult result = promptForVhdDevice(
            this, vhdDeviceDescriptor, error);
        if (result == VhdSetupResult::Cancelled)
            return;
        if (result == VhdSetupResult::Failed) {
            QMessageBox::warning(this, "Cannot create VHD/VHDX entry", error);
            return;
        }
    } else if (templateId == QStringLiteral("wimramdisk")) {
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("Configure Windows PE ramdisk"));
        auto *form = new QFormLayout(&dialog);
        auto *wimPathEdit = new QLineEdit(&dialog);
        auto *sdiPathEdit = new QLineEdit(&dialog);
        auto *loaderPathEdit = new QLineEdit(entryTemplate.path, &dialog);
        auto *systemRootEdit = new QLineEdit(entryTemplate.systemRoot, &dialog);
        wimPathEdit->setPlaceholderText(QStringLiteral("\\sources\\boot.wim"));
        sdiPathEdit->setPlaceholderText(QStringLiteral("\\Boot\\boot.sdi"));
        loaderPathEdit->setPlaceholderText(QStringLiteral("\\Windows\\System32\\Boot\\winload.efi"));
        systemRootEdit->setPlaceholderText(QStringLiteral("\\Windows"));
        form->addRow(QStringLiteral("WIM image path:"), wimPathEdit);
        form->addRow(QStringLiteral("Ramdisk SDI path:"), sdiPathEdit);
        form->addRow(QStringLiteral("Windows loader path:"), loaderPathEdit);
        form->addRow(QStringLiteral("Windows directory:"), systemRootEdit);
        auto *buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() != QDialog::Accepted)
            return;

        const QString wimPath = wimPathEdit->text().trimmed();
        sdiPath = sdiPathEdit->text().trimmed();
        loaderPath = loaderPathEdit->text().trimmed();
        systemRoot = systemRootEdit->text().trimmed();
        const QStringList windowsPaths = {loaderPath, systemRoot};
        const QString invalidCharacters = QStringLiteral("<>:\"|?*");
        const auto validPath = [&invalidCharacters](const QString &path) {
            if (!path.startsWith(QLatin1Char('\\')) ||
                path.endsWith(QLatin1Char('\\')) ||
                path.contains(QLatin1Char('/')))
                return false;
            for (const QChar character : path) {
                if (character.unicode() < 0x20 || invalidCharacters.contains(character))
                    return false;
            }
            return true;
        };
        if (!validPath(wimPath) ||
            (!sdiPath.isEmpty() && !validPath(sdiPath)) ||
            std::any_of(windowsPaths.cbegin(), windowsPaths.cend(),
                        [&validPath](const QString &path) { return !validPath(path); })) {
            QMessageBox::warning(
                this, QStringLiteral("Invalid Windows path"),
                QStringLiteral("Enter each WIM, SDI, loader, and Windows directory path as an absolute Windows path beginning with a backslash."));
            return;
        }

        ramdiskOptionsGuid = QUuid::createUuid()
            .toString(QUuid::WithoutBraces).toLower();
        QString error;
        if (!buildBcdRamdiskDeviceDescriptor(
                wimPath, ramdiskOptionsGuid, ramdiskDeviceDescriptor, error)) {
            QMessageBox::warning(this, QStringLiteral("Cannot create WIM entry"), error);
            return;
        }
    }

    const hive_node_h objects = findChildNode(hivex_root(hive), QStringLiteral("Objects"));
    if (!objects) {
        QMessageBox::critical(this, "Create failed", "The BCD store has no Objects key.");
        return;
    }

    const QString guid = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
    const QByteArray objectName = QStringLiteral("{%1}").arg(guid).toUtf8();
    const hive_node_h object = hivex_node_add_child(hive, objects, objectName.constData());
    if (!object) {
        QMessageBox::critical(this, "Create failed", "Could not create the BCD object.");
        return;
    }

    hive_node_h ramdiskOptionsObject = 0;
    if (!ramdiskDeviceDescriptor.isEmpty()) {
        const QByteArray optionsName = QStringLiteral("{%1}").arg(ramdiskOptionsGuid).toUtf8();
        ramdiskOptionsObject = hivex_node_add_child(
            hive, objects, optionsName.constData());
        if (!ramdiskOptionsObject) {
            hivex_node_delete_child(hive, object);
            QMessageBox::critical(this, "Create failed",
                                  "Could not create the ramdisk options object.");
            return;
        }
    }
    const auto deleteCreatedObjects = [this, object, ramdiskOptionsObject]() {
        if (ramdiskOptionsObject)
            hivex_node_delete_child(hive, ramdiskOptionsObject);
        hivex_node_delete_child(hive, object);
    };

    const hive_node_h objectDescription = hivex_node_add_child(hive, object, "Description");
    const hive_node_h elements = hivex_node_add_child(hive, object, "Elements");
    const hive_node_h descriptionElement = elements
        ? hivex_node_add_child(hive, elements, "12000004") : 0;
    if (!objectDescription || !elements || !descriptionElement) {
        deleteCreatedObjects();
        QMessageBox::critical(this, "Create failed", "Could not initialize the BCD object structure.");
        return;
    }

    QByteArray typeData;
    for (int byteIndex = 0; byteIndex < 4; ++byteIndex)
        typeData.append(static_cast<char>((entryTemplate.objectType >> (byteIndex * 8)) & 0xff));
    QByteArray typeName = QByteArrayLiteral("Type");
    hive_set_value typeValue = {typeName.data(), hive_t_REG_DWORD,
                                static_cast<size_t>(typeData.size()), typeData.data()};

    QByteArray textData;
    for (const QChar character : description) {
        const quint16 codeUnit = character.unicode();
        textData.append(static_cast<char>(codeUnit & 0xff));
        textData.append(static_cast<char>((codeUnit >> 8) & 0xff));
    }
    textData.append('\0');
    textData.append('\0');
    QByteArray elementName = QByteArrayLiteral("Element");
    hive_set_value descriptionValue = {elementName.data(), hive_t_REG_SZ,
                                       static_cast<size_t>(textData.size()), textData.data()};
    if (hivex_node_set_value(hive, objectDescription, &typeValue, 0) == -1 ||
        hivex_node_set_value(hive, descriptionElement, &descriptionValue, 0) == -1) {
        deleteCreatedObjects();
        QMessageBox::critical(this, "Create failed", "Could not write the BCD object metadata.");
        return;
    }

    const auto addStringElement = [this](hive_node_h parentElements,
                                         const QString &id, const QString &text) {
        const QByteArray elementId = id.toUtf8();
        const hive_node_h element = hivex_node_add_child(
            hive, parentElements, elementId.constData());
        if (!element)
            return false;
        QByteArray data;
        for (const QChar character : text) {
            const quint16 codeUnit = character.unicode();
            data.append(static_cast<char>(codeUnit & 0xff));
            data.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        data.append('\0');
        data.append('\0');
        QByteArray key = QByteArrayLiteral("Element");
        hive_set_value value = {key.data(), hive_t_REG_SZ,
                                static_cast<size_t>(data.size()), data.data()};
        if (hivex_node_set_value(hive, element, &value, 0) == -1) {
            hivex_node_delete_child(hive, element);
            return false;
        }
        return true;
    };

    const auto addBinaryElement = [this](hive_node_h parentElements,
                                         const QString &id, const QByteArray &data) {
        const QByteArray elementId = id.toUtf8();
        const hive_node_h element = hivex_node_add_child(
            hive, parentElements, elementId.constData());
        if (!element)
            return false;
        QByteArray key = QByteArrayLiteral("Element");
        hive_set_value value = {
            key.data(), hive_t_REG_BINARY,
            static_cast<size_t>(data.size()),
            const_cast<char *>(data.constData())
        };
        if (hivex_node_set_value(hive, element, &value, 0) == -1) {
            hivex_node_delete_child(hive, element);
            return false;
        }
        return true;
    };

    if ((!loaderPath.isEmpty() &&
         !addStringElement(elements, QStringLiteral("12000002"), loaderPath)) ||
        (!systemRoot.isEmpty() &&
         !addStringElement(elements, QStringLiteral("22000002"), systemRoot))) {
        deleteCreatedObjects();
        QMessageBox::critical(this, "Create failed", "Could not write the boot-entry path settings.");
        return;
    }

    if (!vhdDeviceDescriptor.isEmpty()) {
        if (!addBinaryElement(elements, QStringLiteral("11000001"), vhdDeviceDescriptor) ||
            !addBinaryElement(elements, QStringLiteral("21000001"), vhdDeviceDescriptor)) {
            deleteCreatedObjects();
            QMessageBox::critical(this, "Create failed",
                                  "Could not write the VHD/VHDX device elements.");
            return;
        }
    }

    if (!ramdiskDeviceDescriptor.isEmpty()) {
        const hive_node_h optionsDescriptionKey = hivex_node_add_child(
            hive, ramdiskOptionsObject, "Description");
        const hive_node_h optionsElements = hivex_node_add_child(
            hive, ramdiskOptionsObject, "Elements");
        const hive_node_h optionsNameElement = optionsElements
            ? hivex_node_add_child(hive, optionsElements, "12000004") : 0;
        QByteArray optionsTypeData;
        for (int index = 0; index < 4; ++index)
            optionsTypeData.append(static_cast<char>((0x30000000u >> (index * 8)) & 0xff));
        QByteArray optionsTypeName = QByteArrayLiteral("Type");
        hive_set_value optionsType = {
            optionsTypeName.data(), hive_t_REG_DWORD,
            static_cast<size_t>(optionsTypeData.size()), optionsTypeData.data()
        };
        const QString optionsDescriptionText = QStringLiteral("Ramdisk Options");
        QByteArray optionsDescriptionData;
        for (const QChar character : optionsDescriptionText) {
            const quint16 codeUnit = character.unicode();
            optionsDescriptionData.append(static_cast<char>(codeUnit & 0xff));
            optionsDescriptionData.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        optionsDescriptionData.append('\0');
        optionsDescriptionData.append('\0');
        QByteArray elementKey = QByteArrayLiteral("Element");
        hive_set_value optionsDescriptionValue = {
            elementKey.data(), hive_t_REG_SZ,
            static_cast<size_t>(optionsDescriptionData.size()),
            optionsDescriptionData.data()
        };
        if (!optionsDescriptionKey || !optionsElements || !optionsNameElement ||
            hivex_node_set_value(hive, optionsDescriptionKey, &optionsType, 0) == -1 ||
            hivex_node_set_value(hive, optionsNameElement, &optionsDescriptionValue, 0) == -1 ||
            (!sdiPath.isEmpty() &&
             (!addStringElement(optionsElements, QStringLiteral("32000004"), sdiPath) ||
              !addBinaryElement(optionsElements, QStringLiteral("31000003"),
                                buildBcdRamdiskSdiDeviceDescriptor()))) ||
            !addBinaryElement(elements, QStringLiteral("11000001"), ramdiskDeviceDescriptor) ||
            !addBinaryElement(elements, QStringLiteral("21000001"), ramdiskDeviceDescriptor) ||
            !addBinaryElement(elements, QStringLiteral("26000010"), QByteArray(1, '\1')) ||
            !addBinaryElement(elements, QStringLiteral("26000022"), QByteArray(1, '\1'))) {
            deleteCreatedObjects();
            QMessageBox::critical(this, "Create failed",
                                  "Could not write the WIM/Ramdisk device elements.");
            return;
        }
    }

    bool copiedBootDevice = false;
    if (entryTemplate.copyBootManagerDevice) {
        const hive_node_h bootManager = findChildNode(
            objects, QStringLiteral("{9dea862c-5cdd-4e70-acc1-f32b344d4795}"));
        const hive_node_h bootManagerElements = bootManager
            ? findChildNode(bootManager, QStringLiteral("Elements")) : 0;
        const hive_node_h sourceDevice = bootManagerElements
            ? findChildNode(bootManagerElements, QStringLiteral("11000001")) : 0;
        HiveNodeSnapshot deviceSnapshot;
        if (sourceDevice && captureNode(sourceDevice, deviceSnapshot))
            copiedBootDevice = cloneNode(deviceSnapshot, elements) != 0;
    }

    modified = true;
    refreshBootTree(guid);
    QString status = QStringLiteral("Created '%1'.").arg(description);
    if (entryTemplate.copyBootManagerDevice && !copiedBootDevice) {
        status += QStringLiteral(" Add its device before using it.");
    } else if (!entryTemplate.copyBootManagerDevice && loaderPath.isEmpty()) {
        status += QStringLiteral(" Add its device and path before using it.");
    }
    status += QStringLiteral(" Unsaved changes.");
    statusLabel->setText(status);
    updateActions();
}

void MainWindow::copySelectedBootEntry() {
    QTreeWidgetItem *item = bootTree->currentItem();
    if (!item)
        return;
    const hive_node_h object = static_cast<hive_node_h>(item->data(0, Qt::UserRole).toULongLong());
    hasObjectClipboard = object && captureNode(object, objectClipboard);
}

void MainWindow::cutSelectedBootEntry() {
    copySelectedBootEntry();
    if (hasObjectClipboard)
        deleteSelectedBootEntry();
}

void MainWindow::deleteSelectedBootEntry() {
    QTreeWidgetItem *item = bootTree->currentItem();
    if (!item)
        return;
    const hive_node_h object = static_cast<hive_node_h>(item->data(0, Qt::UserRole).toULongLong());
    const QString guid = item->data(0, Qt::UserRole + 1).toString();
    if (!object || guid.compare(QStringLiteral("{9dea862c-5cdd-4e70-acc1-f32b344d4795}"),
                                 Qt::CaseInsensitive) == 0) {
        QMessageBox::information(this, "Cannot delete entry", "The Windows Boot Manager object is protected.");
        return;
    }
    if (QMessageBox::warning(this, "Delete boot entry",
                             QStringLiteral("Delete '%1' (%2) from the in-memory BCD store?")
                                 .arg(item->text(0), guid),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    if (hivex_node_delete_child(hive, object) == -1) {
        QMessageBox::critical(this, "Delete failed", "libhivex could not delete the selected BCD object.");
        return;
    }
    modified = true;
    refreshBootTree();
    updateActions();
}

void MainWindow::pasteBootEntry() {
    if (!hive || !hasObjectClipboard)
        return;
    const hive_node_h objects = findChildNode(hivex_root(hive), QStringLiteral("Objects"));
    if (!objects)
        return;
    const QString guid = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
    const hive_node_h newObject = cloneNode(objectClipboard, objects,
                                             QStringLiteral("{%1}").arg(guid));
    if (!newObject) {
        QMessageBox::critical(this, "Paste failed", "Could not copy the BCD object into this store.");
        return;
    }
    modified = true;
    refreshBootTree(guid);
    updateActions();
}

void MainWindow::cutSelectedElement() {
    const int row = bootTable->currentRow();
    if (row < 0 || !bootTable->item(row, 0))
        return;
    const hive_node_h element = static_cast<hive_node_h>(
        bootTable->item(row, 0)->data(Qt::UserRole + 1).toULongLong());
    if (!element || !captureNode(element, elementClipboard))
        return;
    hasElementClipboard = true;
    deleteSelectedElement();
}

void MainWindow::deleteSelectedElement() {
    const int row = bootTable->currentRow();
    if (row < 0 || !bootTable->item(row, 0))
        return;
    const hive_node_h element = static_cast<hive_node_h>(
        bootTable->item(row, 0)->data(Qt::UserRole + 1).toULongLong());
    if (!element)
        return;
    if (QMessageBox::warning(this, "Delete BCD element",
                             QStringLiteral("Delete '%1' from this object in the in-memory BCD store?")
                                 .arg(bootTable->item(row, 0)->text()),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (hivex_node_delete_child(hive, element) == -1) {
        QMessageBox::critical(this, "Delete failed", "libhivex could not delete the selected element.");
        return;
    }
    modified = true;
    showBootObjectValues(bootTree->currentItem(), nullptr);
}

void MainWindow::pasteElement() {
    if (!hive || !hasElementClipboard)
        return;
    const int row = bootTable->currentRow();
    if (row < 0 || !bootTable->item(row, 0))
        return;
    QTreeWidgetItem *bootObject = bootTree->currentItem();
    const hive_node_h object = bootObject
        ? static_cast<hive_node_h>(bootObject->data(0, Qt::UserRole).toULongLong()) : 0;
    const hive_node_h parent = object
        ? findChildNode(object, QStringLiteral("Elements")) : 0;
    if (!parent)
        return;
    const QByteArray elementName = elementClipboard.name.toUtf8();
    const hive_node_h existing = hivex_node_get_child(hive, parent, elementName.constData());
    if (existing) {
        if (QMessageBox::question(this, "Replace BCD element",
                                  QStringLiteral("Replace the existing element '%1'?")
                                      .arg(elementClipboard.name),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        if (hivex_node_delete_child(hive, existing) == -1)
            return;
    }
    if (!cloneNode(elementClipboard, parent)) {
        QMessageBox::critical(this, "Paste failed", "Could not paste this BCD element.");
        return;
    }
    modified = true;
    showBootObjectValues(bootTree->currentItem(), nullptr);
}

void MainWindow::createNewField() {
    if (!hive)
        return;

    QTreeWidgetItem *bootObject = bootTree->currentItem();
    const hive_node_h object = bootObject
        ? static_cast<hive_node_h>(bootObject->data(0, Qt::UserRole).toULongLong()) : 0;
    const hive_node_h elements = object
        ? findChildNode(object, QStringLiteral("Elements")) : 0;
    if (!elements) {
        QMessageBox::warning(this, "Cannot create field",
                             "Select a boot object with an Elements section first.");
        return;
    }

    struct FieldChoice {
        QString label;
        QString id;
    };
    const QList<FieldChoice> fields = {
        {QStringLiteral("Application path"), QStringLiteral("12000002")},
        {QStringLiteral("Description"), QStringLiteral("12000004")},
        {QStringLiteral("Locale"), QStringLiteral("12000005")},
        {QStringLiteral("Default boot entry"), QStringLiteral("23000003")},
        {QStringLiteral("Inherit"), QStringLiteral("14000006")},
        {QStringLiteral("Recovery sequence"), QStringLiteral("14000008")},
        {QStringLiteral("Display message override"), QStringLiteral("15000066")},
        {QStringLiteral("Boot debug"), QStringLiteral("16000010")},
        {QStringLiteral("Kernel debug"), QStringLiteral("16000011")},
        {QStringLiteral("Emergency Management Services"), QStringLiteral("16000020")},
        {QStringLiteral("VGA mode"), QStringLiteral("16000040")},
        {QStringLiteral("Boot log"), QStringLiteral("16000041")},
        {QStringLiteral("Advanced options"), QStringLiteral("16000042")},
        {QStringLiteral("Options edit"), QStringLiteral("16000043")},
        {QStringLiteral("FVE boot"), QStringLiteral("16000044")},
        {QStringLiteral("Legacy APIC mode"), QStringLiteral("16000045")},
        {QStringLiteral("Console extended input"), QStringLiteral("16000050")},
        {QStringLiteral("Recovery enabled"), QStringLiteral("16000009")},
        {QStringLiteral("No integrity checks"), QStringLiteral("16000048")},
        {QStringLiteral("Test signing"), QStringLiteral("16000049")},
        {QStringLiteral("Isolated execution context"), QStringLiteral("16000060")},
        {QStringLiteral("Allowed in-memory settings"), QStringLiteral("17000077")},
        {QStringLiteral("NX policy"), QStringLiteral("25000020")},
        {QStringLiteral("Boot menu timeout"), QStringLiteral("25000004")},
        {QStringLiteral("Boot menu policy"), QStringLiteral("25000008")},
        {QStringLiteral("Hypervisor launch type"), QStringLiteral("250000F0")},
        {QStringLiteral("Load options string"), QStringLiteral("12000030")},
        {QStringLiteral("Debugger ignore user-mode exceptions"), QStringLiteral("16000017")},
        {QStringLiteral("Debugger start policy"), QStringLiteral("15000018")},
        {QStringLiteral("USB debugger target name"), QStringLiteral("12000016")},
        {QStringLiteral("Debugger bus parameters"), QStringLiteral("12000019")},
        {QStringLiteral("Network debugger host IP"), QStringLiteral("1500001A")},
        {QStringLiteral("Network debugger port"), QStringLiteral("1500001B")},
        {QStringLiteral("Network debugger DHCP"), QStringLiteral("1600001C")},
        {QStringLiteral("Network debugger key"), QStringLiteral("1200001D")},
        {QStringLiteral("EMS port"), QStringLiteral("15000022")},
        {QStringLiteral("EMS baud rate"), QStringLiteral("15000023")},
        {QStringLiteral("Graphics mode disabled"), QStringLiteral("16000046")},
        {QStringLiteral("Graphics resolution"), QStringLiteral("15000052")},
        {QStringLiteral("Restart on failure"), QStringLiteral("16000053")},
        {QStringLiteral("Boot UX disabled"), QStringLiteral("1600006C")},
        {QStringLiteral("Boot shutdown disabled"), QStringLiteral("16000074")},
        {QStringLiteral("Force FIPS crypto"), QStringLiteral("16000079")},
        {QStringLiteral("Flight signing"), QStringLiteral("1600007E")},
        {QStringLiteral("Detect kernel and HAL"), QStringLiteral("26000010")},
        {QStringLiteral("Kernel path"), QStringLiteral("22000011")},
        {QStringLiteral("HAL path"), QStringLiteral("22000012")},
        {QStringLiteral("Debugger transport path"), QStringLiteral("22000013")},
        {QStringLiteral("PAE policy"), QStringLiteral("25000021")},
        {QStringLiteral("Disable crash auto-reboot"), QStringLiteral("26000024")},
        {QStringLiteral("Use last known good settings"), QStringLiteral("26000025")},
        {QStringLiteral("Allow prerelease signatures"), QStringLiteral("26000027")},
        {QStringLiteral("No low memory"), QStringLiteral("26000030")},
        {QStringLiteral("Remove memory"), QStringLiteral("25000031")},
        {QStringLiteral("Increase user virtual address"), QStringLiteral("25000032")},
        {QStringLiteral("Use VGA driver"), QStringLiteral("26000040")},
        {QStringLiteral("Disable boot display"), QStringLiteral("26000041")},
        {QStringLiteral("Disable VESA BIOS"), QStringLiteral("26000042")},
        {QStringLiteral("Disable VGA mode"), QStringLiteral("26000043")},
        {QStringLiteral("Use physical destination"), QStringLiteral("26000051")},
        {QStringLiteral("Restrict APIC cluster"), QStringLiteral("25000052")},
        {QStringLiteral("Use legacy APIC mode"), QStringLiteral("26000054")},
        {QStringLiteral("X2APIC policy"), QStringLiteral("25000055")},
        {QStringLiteral("Use boot processor only"), QStringLiteral("26000060")},
        {QStringLiteral("Number of processors"), QStringLiteral("25000061")},
        {QStringLiteral("Force maximum processors"), QStringLiteral("26000062")},
        {QStringLiteral("Processor configuration flags"), QStringLiteral("25000063")},
        {QStringLiteral("Maximize processor groups"), QStringLiteral("26000064")},
        {QStringLiteral("Force group awareness"), QStringLiteral("26000065")},
        {QStringLiteral("Processor group size"), QStringLiteral("25000066")},
        {QStringLiteral("Use firmware PCI settings"), QStringLiteral("26000070")},
        {QStringLiteral("MSI policy"), QStringLiteral("25000071")},
        {QStringLiteral("Safe boot"), QStringLiteral("25000080")},
        {QStringLiteral("Safe boot alternate shell"), QStringLiteral("26000081")},
        {QStringLiteral("Boot log initialization"), QStringLiteral("26000090")},
        {QStringLiteral("Verbose object load mode"), QStringLiteral("26000091")},
        {QStringLiteral("Kernel debugger enabled"), QStringLiteral("260000A0")},
        {QStringLiteral("Debugger HAL breakpoint"), QStringLiteral("260000A1")},
        {QStringLiteral("Use platform clock"), QStringLiteral("260000A2")},
        {QStringLiteral("Force legacy platform"), QStringLiteral("260000A3")},
        {QStringLiteral("Disable dynamic tick"), QStringLiteral("260000A5")},
        {QStringLiteral("TSC synchronization policy"), QStringLiteral("250000A6")},
        {QStringLiteral("EMS enabled"), QStringLiteral("260000B0")},
        {QStringLiteral("Driver load failure policy"), QStringLiteral("250000C1")},
        {QStringLiteral("Boot status policy"), QStringLiteral("250000E0")},
        {QStringLiteral("Disable ELAM drivers"), QStringLiteral("260000E1")},
        {QStringLiteral("Hypervisor debugger enabled"), QStringLiteral("260000F2")},
        {QStringLiteral("Hypervisor debugger type"), QStringLiteral("250000F3")},
        {QStringLiteral("Hypervisor debugger port"), QStringLiteral("250000F4")},
        {QStringLiteral("Hypervisor debugger baud rate"), QStringLiteral("250000F5")},
        {QStringLiteral("Hypervisor debugger channel"), QStringLiteral("250000F6")},
        {QStringLiteral("Boot UX policy"), QStringLiteral("250000F7")},
        {QStringLiteral("Hypervisor processor count"), QStringLiteral("250000FA")},
        {QStringLiteral("Hypervisor root processors per node"), QStringLiteral("250000FB")},
        {QStringLiteral("Hypervisor use large VT-TLB"), QStringLiteral("260000FC")},
        {QStringLiteral("TPM boot entropy policy"), QStringLiteral("25000100")},
        {QStringLiteral("Hypervisor IOMMU policy"), QStringLiteral("25000115")},
        {QStringLiteral("Attempt resume"), QStringLiteral("26000005")},
        {QStringLiteral("Display boot menu"), QStringLiteral("26000020")},
        {QStringLiteral("Suppress error display"), QStringLiteral("26000021")},
        {QStringLiteral("BCD device"), QStringLiteral("21000022")},
        {QStringLiteral("BCD file path"), QStringLiteral("22000023")},
        {QStringLiteral("Process custom actions first"), QStringLiteral("26000028")},
        {QStringLiteral("Custom actions list"), QStringLiteral("27000030")},
        {QStringLiteral("Persist boot sequence"), QStringLiteral("26000031")},
        {QStringLiteral("Truncate physical memory"), QStringLiteral("15000007")},
        {QStringLiteral("Bad memory list"), QStringLiteral("1700000A")},
        {QStringLiteral("Allow bad memory access"), QStringLiteral("1600000B")},
        {QStringLiteral("First megabyte policy"), QStringLiteral("1500000C")},
        {QStringLiteral("Relocate physical memory"), QStringLiteral("1500000D")},
        {QStringLiteral("Avoid low physical memory"), QStringLiteral("1500000E")},
        {QStringLiteral("Serial debugger port address"), QStringLiteral("15000012")},
        {QStringLiteral("Serial debugger port"), QStringLiteral("15000013")},
        {QStringLiteral("Serial debugger baud rate"), QStringLiteral("15000014")},
        {QStringLiteral("1394 debugger channel"), QStringLiteral("15000015")},
        {QStringLiteral("BSD log device"), QStringLiteral("11000043")},
        {QStringLiteral("BSD log path"), QStringLiteral("12000044")},
        {QStringLiteral("Configuration access policy"), QStringLiteral("15000047")},
        {QStringLiteral("Font path"), QStringLiteral("1200004A")},
        {QStringLiteral("SI policy"), QStringLiteral("1500004B")},
        {QStringLiteral("FVE band ID"), QStringLiteral("1500004C")},
        {QStringLiteral("Graphics force highest mode"), QStringLiteral("16000054")},
        {QStringLiteral("Hypervisor debugger bus parameters"), QStringLiteral("220000F9")},
        {QStringLiteral("Hypervisor network debugger host IP"), QStringLiteral("250000FD")},
        {QStringLiteral("Hypervisor network debugger port"), QStringLiteral("250000FE")},
        {QStringLiteral("Hypervisor network debugger key"), QStringLiteral("22000110")},
        {QStringLiteral("Hypervisor network debugger DHCP"), QStringLiteral("26000114")},
        {QStringLiteral("Disable XSAVE"), QStringLiteral("2500012B")}
    };
    QStringList fieldLabels;
    QHash<QString, QString> idByField;
    for (const FieldChoice &field : fields) {
        fieldLabels.append(field.label);
        idByField.insert(field.label, field.id);
    }

    bool accepted = false;
    const QString fieldLabel = QInputDialog::getItem(
        this, "Create new BCD field", "Field:", fieldLabels, 0, false, &accepted);
    if (!accepted)
        return;
    const QString elementId = idByField.value(fieldLabel);
    const QByteArray elementName = elementId.toUtf8();
    if (hivex_node_get_child(hive, elements, elementName.constData())) {
        QMessageBox::warning(this, "Field already exists",
                             QStringLiteral("The field '%1' already exists on this boot object.")
                                 .arg(fieldLabel));
        return;
    }

    QByteArray data;
    hive_type dataType = hive_t_REG_BINARY;
    const bool isBoolean = is_bcd_boolean_element(elementId);
    const bool isReference = elementId == QStringLiteral("14000006") ||
        elementId == QStringLiteral("14000008") || elementId == QStringLiteral("23000003");
    const bool isString = elementId.startsWith(QStringLiteral("12"));
    const bool isNumeric = elementId.startsWith(QStringLiteral("15")) ||
        elementId.startsWith(QStringLiteral("17")) ||
        elementId.startsWith(QStringLiteral("25"));

    if (isBoolean) {
        const QStringList options = {QStringLiteral("No"), QStringLiteral("Yes")};
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Value:",
            options, 0, false, &accepted);
        if (!accepted)
            return;
        data.append(selected == QStringLiteral("Yes") ? '\x01' : '\x00');
    } else if (isReference) {
        const QString targetGroup = elementId == QStringLiteral("14000006")
            ? QStringLiteral("Inheritable objects") : QStringLiteral("Application objects");
        QStringList choices;
        QHash<QString, QString> referenceByChoice;
        QTreeWidgetItem *group = nullptr;
        for (int index = 0; index < bootTree->topLevelItemCount(); ++index) {
            QTreeWidgetItem *candidate = bootTree->topLevelItem(index);
            if (candidate->text(0) == targetGroup) {
                group = candidate;
                break;
            }
        }
        if (group) {
            for (int index = 0; index < group->childCount(); ++index) {
                QTreeWidgetItem *item = group->child(index);
                if (elementId == QStringLiteral("14000008") &&
                    !item->text(0).contains(QStringLiteral("recovery"), Qt::CaseInsensitive))
                    continue;
                const QString guid = item->data(0, Qt::UserRole + 1).toString();
                const QString choice = item->text(0);
                if (!guid.isEmpty()) {
                    choices.append(choice);
                    referenceByChoice.insert(choice, guid);
                }
            }
        }
        if (choices.isEmpty() && elementId == QStringLiteral("14000008") && group) {
            for (int index = 0; index < group->childCount(); ++index) {
                QTreeWidgetItem *item = group->child(index);
                const QString guid = item->data(0, Qt::UserRole + 1).toString();
                if (!guid.isEmpty()) {
                    choices.append(item->text(0));
                    referenceByChoice.insert(item->text(0), guid);
                }
            }
        }
        if (choices.isEmpty()) {
            QMessageBox::warning(this, "No matching BCD objects",
                                 elementId == QStringLiteral("14000006")
                                     ? "This store has no inheritable objects to choose from."
                                     : elementId == QStringLiteral("14000008")
                                         ? "This store has no recovery entries to choose from."
                                         : "This store has no application entries to choose from.");
            return;
        }
        choices.sort(Qt::CaseInsensitive);
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Object:",
            choices, 0, false, &accepted);
        if (!accepted)
            return;
        const QString reference = referenceByChoice.value(selected);
        for (const QChar character : reference) {
            const quint16 codeUnit = character.unicode();
            data.append(static_cast<char>(codeUnit & 0xff));
            data.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        data.append('\0');
        data.append('\0');
    } else if (isString) {
        const QString value = QInputDialog::getText(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Value:",
            QLineEdit::Normal, QString(), &accepted);
        if (!accepted)
            return;
        dataType = hive_t_REG_SZ;
        for (const QChar character : value) {
            const quint16 codeUnit = character.unicode();
            data.append(static_cast<char>(codeUnit & 0xff));
            data.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        data.append('\0');
        data.append('\0');
    } else if (elementId == QStringLiteral("15000066")) {
        const QStringList options = {
            QStringLiteral("None"), QStringLiteral("Recovery"),
            QStringLiteral("Startup Repair"), QStringLiteral("Recovery and Startup Repair")
        };
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Value:",
            options, 0, false, &accepted);
        if (!accepted)
            return;
        data = QByteArray(8, '\0');
        data[0] = static_cast<char>(options.indexOf(selected));
    } else if (elementId == QStringLiteral("25000020") ||
               elementId == QStringLiteral("25000008") ||
               elementId == QStringLiteral("250000F0")) {
        QStringList options;
        if (elementId == QStringLiteral("25000020"))
            options = {"OptIn", "OptOut", "AlwaysOn", "AlwaysOff"};
        else if (elementId == QStringLiteral("25000008"))
            options = {"Legacy", "Standard"};
        else
            options = {"Off", "Auto"};
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Value:",
            options, 0, false, &accepted);
        if (!accepted)
            return;
        data = QByteArray(8, '\0');
        data[0] = static_cast<char>(options.indexOf(selected));
    } else if (isNumeric) {
        const int number = QInputDialog::getInt(
            this, QStringLiteral("Create %1").arg(fieldLabel), "Decimal value:",
            0, 0, INT_MAX, 1, &accepted);
        if (!accepted)
            return;
        data = QByteArray(8, '\0');
        for (int index = 0; index < 4; ++index)
            data[index] = static_cast<char>((number >> (index * 8)) & 0xff);
    } else {
        QMessageBox::warning(this, "Unsupported field", "This field type is not available in the creation dialog.");
        return;
    }

    const hive_node_h element = hivex_node_add_child(hive, elements, elementName.constData());
    if (!element) {
        QMessageBox::critical(this, "Create failed", "Could not create the BCD field.");
        return;
    }
    QByteArray valueName = QByteArrayLiteral("Element");
    hive_set_value value = {valueName.data(), dataType,
                            static_cast<size_t>(data.size()), data.data()};
    if (hivex_node_set_value(hive, element, &value, 0) == -1) {
        hivex_node_delete_child(hive, element);
        QMessageBox::critical(this, "Create failed", "Could not write the new BCD field.");
        return;
    }
    modified = true;
    showBootObjectValues(bootObject, nullptr);
    statusLabel->setText(QStringLiteral("Created '%1'. Unsaved changes.").arg(fieldLabel));
    updateActions();
}

void MainWindow::showBootObjectValues(QTreeWidgetItem *current, QTreeWidgetItem *) {
    bootTable->setRowCount(0);
    if (!hive || !current)
        return;

    const hive_node_h object = static_cast<hive_node_h>(
        current->data(0, Qt::UserRole).toULongLong());
    if (object == 0) {
        statusLabel->setText(current->text(0));
        updateActions();
        return;
    }
    const hive_node_h objectDescription = findChildNode(object, QStringLiteral("Description"));
    const hive_value_h objectTypeValue = objectDescription
        ? hivex_node_get_value(hive, objectDescription, "Type") : 0;
    const quint32 objectType = objectTypeValue
        ? static_cast<quint32>(hivex_value_dword(hive, objectTypeValue)) : 0;
    const QString guid = current->data(0, Qt::UserRole + 1).toString();
    bootTable->insertRow(0);
    auto *identifierItem = new QTableWidgetItem("Identifier");
    identifierItem->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(0));
    identifierItem->setData(Qt::UserRole + 1, QVariant::fromValue<qulonglong>(object));
    identifierItem->setToolTip("Boot entry identifier for this object");
    bootTable->setItem(0, 0, identifierItem);
    bootTable->setItem(0, 1, new QTableWidgetItem("identifier"));
    bootTable->setItem(0, 2, new QTableWidgetItem(guid));

    const hive_node_h elements = findChildNode(object, QStringLiteral("Elements"));
    if (!elements) {
        statusLabel->setText("This object has no Elements key.");
        updateActions();
        return;
    }

    hive_node_h *elementNodes = hivex_node_children(hive, elements);
    if (!elementNodes)
        return;
    for (hive_node_h *element = elementNodes; *element != 0; ++element) {
        char *rawId = hivex_node_name(hive, *element);
        const QString id = rawId ? QString::fromUtf8(rawId) : QStringLiteral("?");
        free(rawId);

        hive_value_h *values = hivex_node_values(hive, *element);
        if (!values)
            continue;
        for (hive_value_h *value = values; *value != 0; ++value) {
            char *rawName = hivex_value_key(hive, *value);
            const QString valueName = rawName ? QString::fromUtf8(rawName) : QStringLiteral("(default)");
            free(rawName);

            const int row = bootTable->rowCount();
            bootTable->insertRow(row);
            const QString label = bcd_element_name(id, objectType);
            const QString option = bcdedit_option_name(id, objectType);
            auto *nameItem = new QTableWidgetItem(label);
            nameItem->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(*value));
            nameItem->setData(Qt::UserRole + 1, QVariant::fromValue<qulonglong>(*element));
            const QString setting = option.isEmpty()
                ? QStringLiteral("Other BCD setting")
                : QStringLiteral("/%1").arg(option);
            nameItem->setToolTip(QStringLiteral("%1\nBCD element ID: %2\nHive value: %3")
                .arg(option.isEmpty() ? QStringLiteral("No Windows setting mapping")
                                      : QStringLiteral("Windows setting: %1").arg(setting),
                     id, valueName));
            bootTable->setItem(row, 0, nameItem);
            auto *settingItem = new QTableWidgetItem(setting);
            settingItem->setToolTip(QStringLiteral("Windows setting %1\nBCD element ID: %2")
                .arg(setting, id));
            bootTable->setItem(row, 1, settingItem);
            const int bcdValueType = id.size() >= 2 ? id.at(1).digitValue() : -1;
            QString storedData = bcdValueType == 1
                ? deviceValueText(*value)
                : is_bcd_boolean_element(id)
                    ? bcd_boolean_value_text(hive, *value)
                    : (option == QStringLiteral("bootmenupolicy") ||
                       option == QStringLiteral("nx") ||
                       option == QStringLiteral("hypervisorlaunchtype"))
                        ? bcd_policy_value_text(hive, *value,
                            option == QStringLiteral("bootmenupolicy")
                                ? QStringLiteral("25000008")
                                : option == QStringLiteral("nx")
                                    ? QStringLiteral("25000020")
                                    : QStringLiteral("250000F0"))
                    : id == QStringLiteral("15000066")
                        ? bcd_display_message_value_text(hive, *value)
                    : bcdValueType == 2
                        ? bcd_string_value_text(hive, *value)
                    : bcdValueType == 3 || bcdValueType == 4
                        ? bcd_reference_value_text(hive, *value)
                    : bcdValueType == 5
                        ? bcd_numeric_value_text(hive, *value)
                    : id == QStringLiteral("17000077")
                        ? bcd_numeric_value_text(hive, *value)
                    : bcdValueType == 7 && id != QStringLiteral("17000077")
                        ? bcd_integer_list_value_text(hive, *value)
                    : value_data_text(hive, *value);
            if (bcdValueType == 3 || bcdValueType == 4) {
                QStringList friendlyReferences;
                for (const QString &reference : bcd_reference_values(hive, *value)) {
                    QString friendlyName = reference;
                    for (int groupIndex = 0; groupIndex < bootTree->topLevelItemCount(); ++groupIndex) {
                        QTreeWidgetItem *group = bootTree->topLevelItem(groupIndex);
                        for (int objectIndex = 0; objectIndex < group->childCount(); ++objectIndex) {
                            QTreeWidgetItem *objectItem = group->child(objectIndex);
                            const QString guid = objectItem->data(0, Qt::UserRole + 1).toString();
                            if (guid.compare(reference, Qt::CaseInsensitive) == 0) {
                                friendlyName = objectItem->text(0);
                                break;
                            }
                        }
                    }
                    friendlyReferences.append(friendlyName);
                }
                storedData = friendlyReferences.isEmpty()
                    ? QStringLiteral("Not configured") : friendlyReferences.join(QStringLiteral(", "));
            }
            bootTable->setItem(row, 2, new QTableWidgetItem(storedData));
        }
        free(values);
    }
    free(elementNodes);
    statusLabel->setText(QStringLiteral("%1  |  %2 setting(s)")
        .arg(current->text(0)).arg(bootTable->rowCount()));
    updateActions();
}

void MainWindow::editSelectedValue() {
    QTableWidget *table = bootTable;
    const int row = table->currentRow();
    if (!hive || row < 0 || !table->item(row, 0))
        return;

    QTableWidgetItem *selectedItem = table->item(row, 0);
    const hive_node_h node = static_cast<hive_node_h>(
        selectedItem->data(Qt::UserRole + 1).toULongLong());
    const hive_value_h value = static_cast<hive_value_h>(
        selectedItem->data(Qt::UserRole).toULongLong());
    if (value == 0)
        return;
    hive_type type;
    size_t length = 0;
    if (hivex_value_type(hive, value, &type, &length) == -1) {
        QMessageBox::critical(this, "Edit failed", "Could not read the selected value's type.");
        return;
    }
    bool accepted = false;
    QByteArray newData;
    hive_node_h pairedDeviceNode = 0;
    QByteArray pairedDeviceData;
    QByteArray pairedOriginalData;
    hive_type pairedOriginalType = hive_t_REG_NONE;
    hive_node_h createdRamdiskOptions = 0;
    QString elementId;
    char *rawElementId = hivex_node_name(hive, node);
    if (rawElementId) {
        elementId = QString::fromUtf8(rawElementId).toUpper();
        free(rawElementId);
    }

    const int bcdValueType = elementId.size() >= 2 ? elementId.at(1).digitValue() : -1;
    const bool isDeviceElement = bcdValueType == 1;
    const bool isObjectElement = bcdValueType == 3;
    const bool isObjectListElement = bcdValueType == 4;
    const bool isIntegerElement = bcdValueType == 5;
    const bool isIntegerListElement = bcdValueType == 7;
    const bool isInheritElement = elementId == QStringLiteral("14000006");
    const bool isRecoverySequenceElement = elementId == QStringLiteral("14000008");
    const bool isBootMenuPolicyElement = elementId == QStringLiteral("25000008") ||
        elementId == QStringLiteral("250000C2");
    const bool isBootMenuTimeoutElement = elementId == QStringLiteral("25000004");
    const bool isNxPolicyElement = elementId == QStringLiteral("25000020");
    const bool isHypervisorLaunchElement = elementId == QStringLiteral("250000F0");
    const bool isDisplayMessageOverrideElement = elementId == QStringLiteral("15000066");
    const bool isAllowedInMemoryElement = elementId == QStringLiteral("17000077");
    const bool isDefaultEntryElement = elementId == QStringLiteral("23000003");
    const bool isResumeObjectElement = elementId == QStringLiteral("23000006");
    const bool isDisplayOrderElement = elementId == QStringLiteral("24000001");
    const bool isToolsDisplayOrderElement = elementId == QStringLiteral("24000010");
    if (is_bcd_boolean_element(elementId)) {
        char *rawData = hivex_value_value(hive, value, &type, &length);
        const QByteArray bytes = rawData ? QByteArray(rawData, static_cast<int>(length)) : QByteArray();
        free(rawData);
        if (type != hive_t_REG_BINARY || bytes.size() != 1 ||
            (static_cast<unsigned char>(bytes.at(0)) != 0 &&
             static_cast<unsigned char>(bytes.at(0)) != 1)) {
            QMessageBox::warning(this, "Unsupported Boolean value",
                                 "This Boolean element is not stored as a single 00 or 01 byte. "
                                 "It was left unchanged.");
            return;
        }

        const QStringList options = {QStringLiteral("No"), QStringLiteral("Yes")};
        const int currentIndex = static_cast<unsigned char>(bytes.at(0)) == 0 ? 0 : 1;
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            QStringLiteral("%1:").arg(selectedItem->text()),
            options, currentIndex, false, &accepted);
        if (!accepted)
            return;

        newData.append(selected == QStringLiteral("Yes") ? '\x01' : '\x00');
    } else if (isDefaultEntryElement || isResumeObjectElement || isDisplayOrderElement ||
               isToolsDisplayOrderElement || isObjectElement || isObjectListElement) {
        const bool isOrder = isObjectListElement;
        const QString groupName = isResumeObjectElement
            ? QStringLiteral("Windows resume objects")
            : isToolsDisplayOrderElement
                ? QStringLiteral("Tools objects")
                : isInheritElement
                    ? QStringLiteral("Inheritable objects")
                    : QStringLiteral("Application objects");
        QTreeWidgetItem *group = nullptr;
        for (int index = 0; index < bootTree->topLevelItemCount(); ++index) {
            QTreeWidgetItem *candidate = bootTree->topLevelItem(index);
            if (candidate->text(0) == groupName) {
                group = candidate;
                break;
            }
        }

        QList<QPair<QString, QString>> entries;
        if (group) {
            for (int index = 0; index < group->childCount(); ++index) {
                QTreeWidgetItem *objectItem = group->child(index);
                if (isRecoverySequenceElement &&
                    !objectItem->text(0).contains(QStringLiteral("recovery"), Qt::CaseInsensitive))
                    continue;
                const QString guid = objectItem->data(0, Qt::UserRole + 1).toString();
                if (!guid.isEmpty())
                    entries.append(qMakePair(objectItem->text(0), guid));
            }
        }
        if (entries.isEmpty() && isRecoverySequenceElement) {
            for (int groupIndex = 0; groupIndex < bootTree->topLevelItemCount(); ++groupIndex) {
                QTreeWidgetItem *candidateGroup = bootTree->topLevelItem(groupIndex);
                if (candidateGroup->text(0) != QStringLiteral("Application objects"))
                    continue;
                for (int index = 0; index < candidateGroup->childCount(); ++index) {
                    QTreeWidgetItem *objectItem = candidateGroup->child(index);
                    const QString guid = objectItem->data(0, Qt::UserRole + 1).toString();
                    if (!guid.isEmpty())
                        entries.append(qMakePair(objectItem->text(0), guid));
                }
            }
        }
        std::sort(entries.begin(), entries.end(), [](const auto &left, const auto &right) {
            return QString::compare(left.first, right.first, Qt::CaseInsensitive) < 0;
        });
        if (entries.isEmpty()) {
            QMessageBox::warning(this, "No matching BCD objects",
                                 QStringLiteral("This store has no entries in '%1'.").arg(groupName));
            return;
        }

        const QStringList currentReferences = bcd_reference_values(hive, value);

        if (isOrder) {
            QDialog dialog(this);
            dialog.setWindowTitle(QStringLiteral("Edit %1").arg(selectedItem->text()));
            auto *layout = new QVBoxLayout(&dialog);
            auto *entryList = new QListWidget(&dialog);
            entryList->setSelectionMode(QAbstractItemView::SingleSelection);
            QHash<QString, QString> labelByGuid;
            for (const auto &entry : entries)
                labelByGuid.insert(entry.second, entry.first);
            for (const QString &guid : currentReferences) {
                if (!labelByGuid.contains(guid))
                    continue;
                auto *item = new QListWidgetItem(labelByGuid.value(guid), entryList);
                item->setData(Qt::UserRole, guid);
                item->setToolTip(guid);
                item->setCheckState(Qt::Checked);
            }
            for (const auto &entry : entries) {
                if (currentReferences.contains(entry.second))
                    continue;
                auto *item = new QListWidgetItem(entry.first, entryList);
                item->setData(Qt::UserRole, entry.second);
                item->setToolTip(entry.second);
                item->setCheckState(Qt::Unchecked);
            }
            layout->addWidget(entryList);
            auto *orderButtons = new QHBoxLayout();
            auto *moveUpButton = new QPushButton("Move up", &dialog);
            auto *moveDownButton = new QPushButton("Move down", &dialog);
            orderButtons->addWidget(moveUpButton);
            orderButtons->addWidget(moveDownButton);
            orderButtons->addStretch();
            layout->addLayout(orderButtons);
            const auto moveCurrentItem = [entryList](int offset) {
                const int row = entryList->currentRow();
                const int destination = row + offset;
                if (row < 0 || destination < 0 || destination >= entryList->count())
                    return;
                QListWidgetItem *item = entryList->takeItem(row);
                entryList->insertItem(destination, item);
                entryList->setCurrentRow(destination);
            };
            connect(moveUpButton, &QPushButton::clicked, &dialog,
                    [moveCurrentItem]() { moveCurrentItem(-1); });
            connect(moveDownButton, &QPushButton::clicked, &dialog,
                    [moveCurrentItem]() { moveCurrentItem(1); });
            auto *buttonBox = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            layout->addWidget(buttonBox);
            connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() != QDialog::Accepted)
                return;
            for (int index = 0; index < entryList->count(); ++index) {
                QListWidgetItem *item = entryList->item(index);
                if (item->checkState() != Qt::Checked)
                    continue;
                const QString guid = item->data(Qt::UserRole).toString();
                for (const QChar character : guid) {
                    const quint16 codeUnit = character.unicode();
                    newData.append(static_cast<char>(codeUnit & 0xff));
                    newData.append(static_cast<char>((codeUnit >> 8) & 0xff));
                }
                newData.append('\0');
                newData.append('\0');
            }
            newData.append('\0');
            newData.append('\0');
        } else {
            QDialog dialog(this);
            dialog.setWindowTitle(QStringLiteral("Edit %1").arg(selectedItem->text()));
            auto *layout = new QVBoxLayout(&dialog);
            auto *entryCombo = new QComboBox(&dialog);
            entryCombo->addItem("Not configured", QString());
            for (const auto &entry : entries) {
                const int index = entryCombo->count();
                entryCombo->addItem(entry.first, entry.second);
                entryCombo->setItemData(index, entry.second, Qt::ToolTipRole);
            }
            const QString currentReference = currentReferences.value(0);
            const int currentIndex = entryCombo->findData(currentReference);
            entryCombo->setCurrentIndex(currentIndex >= 0 ? currentIndex : 0);
            layout->addWidget(entryCombo);
            auto *buttonBox = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            layout->addWidget(buttonBox);
            connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() != QDialog::Accepted)
                return;
            const QString guid = entryCombo->currentData().toString();
            for (const QChar character : guid) {
                const quint16 codeUnit = character.unicode();
                newData.append(static_cast<char>(codeUnit & 0xff));
                newData.append(static_cast<char>((codeUnit >> 8) & 0xff));
            }
            newData.append('\0');
            newData.append('\0');
        }
    } else if (isBootMenuTimeoutElement) {
        if (type != hive_t_REG_BINARY || length < sizeof(quint32)) {
            QMessageBox::warning(this, "Unsupported timeout value",
                                 "This boot-menu timeout is not stored as a supported binary number.");
            return;
        }
        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length)) : QByteArray();
        free(rawData);
        const quint32 currentValue = static_cast<quint32>(static_cast<unsigned char>(newData.at(0))) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(1))) << 8) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(2))) << 16) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(3))) << 24);
        const int selectedValue = QInputDialog::getInt(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            "Timeout in seconds:", static_cast<int>(qMin(currentValue, quint32(INT_MAX))),
            0, INT_MAX, 1, &accepted);
        if (!accepted)
            return;
        for (int index = 0; index < 4; ++index)
            newData[index] = static_cast<char>((static_cast<quint32>(selectedValue) >> (index * 8)) & 0xff);
    } else if (isDeviceElement) {
        if (type != hive_t_REG_BINARY) {
            QMessageBox::warning(this, "Unsupported device value",
                                 "This BCD device element is not stored as a binary device descriptor.");
            return;
        }

        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length)) : QByteArray();
        free(rawData);
        if (newData.isEmpty()) {
            QMessageBox::warning(this, "Invalid device value", "The BCD device descriptor is empty.");
            return;
        }

        int partitionGuidOffset = -1;
        int partitionGuidPriority = -1;
        PartitionMountLocation currentLocation;
        QStringList mountChoices;
        QHash<QString, QByteArray> guidByChoice;
        for (auto mount = partitionMounts.cbegin(); mount != partitionMounts.cend(); ++mount) {
            if (mount.key().size() != 16)
                continue;
            if (newData.contains(mount.key())) {
                const int priority = mount->matchPriority();
                if (priority > partitionGuidPriority) {
                    partitionGuidOffset = newData.indexOf(mount.key());
                    currentLocation = mount.value();
                    partitionGuidPriority = priority;
                }
            }
            if (mount->mountPoints.isEmpty())
                continue;
            const QString displayText = mount->displayText();
            if (!guidByChoice.contains(displayText)) {
                mountChoices.append(displayText);
                guidByChoice.insert(displayText, mount.key());
            }
        }

        mountChoices.sort(Qt::CaseInsensitive);

        enum class DeviceTabSelection {
            Partition,
            Vhd,
            Ramdisk
        };
        DeviceTabSelection deviceSelection = DeviceTabSelection::Partition;
        QByteArray selectedDescriptor;
        QString selectedSdiPath;
        QString selectedRamdiskOptionsGuid;
        {
            QDialog dialog(this);
            dialog.setWindowTitle(elementId == QStringLiteral("11000001")
                                      ? "Choose application device"
                                      : "Choose boot device");
            auto *layout = new QVBoxLayout(&dialog);
            auto *deviceTabs = new QTabWidget(&dialog);

            auto *partitionPage = new QWidget(deviceTabs);
            auto *partitionLayout = new QVBoxLayout(partitionPage);
            auto *currentMountLabel = new QLabel(
                QStringLiteral("Current Linux mount point(s): %1\nLinux partition: %2")
                    .arg(currentLocation.mountPoints.isEmpty()
                             ? QStringLiteral("Not mounted")
                             : currentLocation.mountPoints.join(QStringLiteral(", ")),
                         currentLocation.devicePath),
                partitionPage);
            currentMountLabel->setWordWrap(true);
            partitionLayout->addWidget(currentMountLabel);

            partitionLayout->addWidget(new QLabel("Target Disk / Drive:", partitionPage));
            auto *diskCombo = new QComboBox(partitionPage);

            QStringList diskChoices;
            for (const QString &choice : mountChoices) {
                QString devPath;
                int devIdx = choice.indexOf("/dev/");
                if (devIdx != -1) {
                    int endDev = devIdx;
                    while (endDev < choice.length() && !choice.at(endDev).isSpace() && choice.at(endDev) != ')')
                        endDev++;
                    devPath = choice.mid(devIdx, endDev - devIdx);
                }

                QString disk = devPath;
                if (!disk.isEmpty()) {
                    if (disk.contains(QRegularExpression("nvme[0-9]+n[0-9]+p[0-9]+")) || disk.contains(QRegularExpression("mmcblk[0-9]+p[0-9]+"))) {
                        int pIdx = disk.lastIndexOf('p');
                        if (pIdx != -1) {
                            disk = disk.left(pIdx);
                        }
                    } else {
                        int idx = disk.length() - 1;
                        while (idx >= 0 && disk.at(idx).isDigit()) {
                            idx--;
                        }
                        disk = disk.left(idx + 1);
                    }
                }
                if (disk.isEmpty()) {
                    disk = devPath;
                }

                if (!diskChoices.contains(disk) && !disk.isEmpty()) {
                    diskChoices.append(disk);
                }
            }
            if (diskChoices.isEmpty())
                diskChoices.append("System Disks");
            diskCombo->addItems(diskChoices);
            partitionLayout->addWidget(diskCombo);

            partitionLayout->addWidget(
                new QLabel("Target Partition / Mountpoint:", partitionPage));
            auto *partitionCombo = new QComboBox(partitionPage);
            partitionLayout->addWidget(partitionCombo);

            QString currentDisk;
            for (const QString &disk : diskChoices) {
                if (currentLocation.devicePath.contains(disk)) {
                    currentDisk = disk;
                    break;
                }
            }
            if (!currentDisk.isEmpty()) {
                diskCombo->setCurrentText(currentDisk);
            }

            auto updatePartitions = [partitionCombo, mountChoices](const QString &selectedDisk) {
                partitionCombo->clear();
                for (const QString &choice : mountChoices) {
                    if (!selectedDisk.isEmpty() && choice.contains(selectedDisk)) {
                        partitionCombo->addItem(choice);
                    }
                }
                if (partitionCombo->count() == 0)
                    partitionCombo->addItems(mountChoices);
            };

            updatePartitions(diskCombo->currentText());

            int currentIndex = partitionCombo->findText(currentLocation.displayText());
            if (currentIndex != -1) {
                partitionCombo->setCurrentIndex(currentIndex);
            } else if (partitionCombo->count() > 0) {
                partitionCombo->setCurrentIndex(0);
            }

            QObject::connect(diskCombo, &QComboBox::currentTextChanged, updatePartitions);

            deviceTabs->addTab(partitionPage, QStringLiteral("Partition"));

            auto *vhdPage = new QWidget(deviceTabs);
            auto *vhdLayout = new QVBoxLayout(vhdPage);
            vhdLayout->addWidget(new QLabel(
                QStringLiteral("Select a VHD/VHDX image. BCDScribe inspects it read-only and creates a boot-device descriptor."),
                vhdPage));
            auto *vhdStatus = new QLabel(QStringLiteral("No VHD/VHDX image selected."), vhdPage);
            vhdStatus->setWordWrap(true);
            vhdLayout->addWidget(vhdStatus);
            auto *selectVhdButton = new QPushButton(
                QStringLiteral("Select VHD/VHDX image..."), vhdPage);
            vhdLayout->addWidget(selectVhdButton);
            vhdLayout->addStretch();
            QByteArray vhdDescriptor;
            connect(selectVhdButton, &QPushButton::clicked, &dialog, [&]() {
                QByteArray descriptor;
                QString error;
                const VhdSetupResult result = promptForVhdDevice(
                    &dialog, descriptor, error);
                if (result == VhdSetupResult::Failed) {
                    QMessageBox::warning(&dialog,
                                         QStringLiteral("Cannot configure VHD/VHDX device"), error);
                } else if (result == VhdSetupResult::Ready) {
                    vhdDescriptor = descriptor;
                    vhdStatus->setText(QStringLiteral("VHD/VHDX device ready."));
                }
            });
            deviceTabs->addTab(vhdPage, QStringLiteral("VHD/VHDX"));

            auto *ramdiskPage = new QWidget(deviceTabs);
            auto *ramdiskLayout = new QFormLayout(ramdiskPage);
            auto *wimPathEdit = new QLineEdit(ramdiskPage);
            auto *sdiPathEdit = new QLineEdit(ramdiskPage);
            wimPathEdit->setPlaceholderText(QStringLiteral("\\sources\\boot.wim"));
            sdiPathEdit->setPlaceholderText(QStringLiteral("\\Boot\\boot.sdi"));
            ramdiskLayout->addRow(QStringLiteral("WIM image path:"), wimPathEdit);
            ramdiskLayout->addRow(QStringLiteral("Ramdisk SDI (boot.sdi) path:"),
                                  sdiPathEdit);
            ramdiskLayout->addRow(new QLabel(
                QStringLiteral("Enter paths relative to the selected Windows boot partition."),
                ramdiskPage));
            deviceTabs->addTab(ramdiskPage, QStringLiteral("WIM/Ramdisk"));

            layout->addWidget(deviceTabs);

            auto *buttonBox = new QDialogButtonBox(
                QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            layout->addWidget(buttonBox);

            QObject::connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            QObject::connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

            accepted = false;
            if (dialog.exec() == QDialog::Accepted) {
                const int selectedTab = deviceTabs->currentIndex();
                if (selectedTab == 0) {
                    if (partitionGuidOffset < 0) {
                        QMessageBox::warning(
                            this, QStringLiteral("Unknown partition device"),
                            QStringLiteral("The current descriptor has no partition identifier known to lsblk. Select the VHD/VHDX or WIM/Ramdisk tab instead."));
                    } else if (mountChoices.isEmpty()) {
                        QMessageBox::warning(
                            this, QStringLiteral("No mounted partitions"),
                            QStringLiteral("lsblk did not report any mounted partitions to choose from."));
                    } else {
                        const QByteArray partitionGuid =
                            guidByChoice.value(partitionCombo->currentText());
                        if (partitionGuid.size() != 16) {
                            QMessageBox::warning(
                                this, QStringLiteral("Invalid partition"),
                                QStringLiteral("Could not resolve the selected partition identifier."));
                        } else {
                            newData.replace(partitionGuidOffset, partitionGuid.size(),
                                            partitionGuid);
                            selectedDescriptor = newData;
                            deviceSelection = DeviceTabSelection::Partition;
                            accepted = true;
                        }
                    }
                } else if (selectedTab == 1) {
                    if (vhdDescriptor.isEmpty()) {
                        QMessageBox::warning(
                            this, QStringLiteral("VHD/VHDX not selected"),
                            QStringLiteral("Select and inspect a VHD/VHDX image before continuing."));
                    } else {
                        selectedDescriptor = vhdDescriptor;
                        deviceSelection = DeviceTabSelection::Vhd;
                        accepted = true;
                    }
                } else {
                    selectedRamdiskOptionsGuid = QUuid::createUuid()
                                                     .toString(QUuid::WithoutBraces)
                                                     .toLower();
                    QString error;
                    if (!buildBcdRamdiskDeviceDescriptor(
                            wimPathEdit->text().trimmed(),
                            selectedRamdiskOptionsGuid, selectedDescriptor, error)) {
                        QMessageBox::warning(
                            this, QStringLiteral("Invalid WIM/Ramdisk device"), error);
                    } else {
                        selectedSdiPath = sdiPathEdit->text().trimmed();
                        const QString invalidCharacters = QStringLiteral("<>:\"|?*");
                        bool validSdiPath = true;
                        if (!selectedSdiPath.isEmpty()) {
                            validSdiPath =
                                selectedSdiPath.startsWith(QLatin1Char('\\')) &&
                                !selectedSdiPath.endsWith(QLatin1Char('\\')) &&
                                !selectedSdiPath.contains(QLatin1Char('/'));
                            for (const QChar character : selectedSdiPath) {
                                if (character.unicode() < 0x20 ||
                                    invalidCharacters.contains(character)) {
                                    validSdiPath = false;
                                    break;
                                }
                            }
                        }
                        if (!validSdiPath) {
                            QMessageBox::warning(
                                this, QStringLiteral("Invalid SDI path"),
                                QStringLiteral("Enter the boot.sdi path as an absolute Windows path beginning with a backslash."));
                            selectedDescriptor.clear();
                        } else {
                            deviceSelection = DeviceTabSelection::Ramdisk;
                            accepted = true;
                        }
                    }
                }
            }
        }

        if (!accepted)
            return;

        newData = selectedDescriptor;
        const hive_node_h bootObject = static_cast<hive_node_h>(
            selectedItem->data(Qt::UserRole + 1).toULongLong());
        const hive_node_h bootElements = bootObject
                                             ? findChildNode(bootObject, QStringLiteral("Elements"))
                                             : 0;
        const QString pairedElementId = elementId == QStringLiteral("11000001")
                                            ? QStringLiteral("21000001")
                                            : QStringLiteral("11000001");
        const hive_node_h pairedElement = bootElements
                                              ? findChildNode(bootElements, pairedElementId)
                                              : 0;
        pairedDeviceNode = pairedElement;
        if (pairedDeviceNode) {
            hive_value_h pairedValue = hivex_node_get_value(
                hive, pairedDeviceNode, "Element");
            if (!pairedValue) {
                QMessageBox::warning(
                    this, QStringLiteral("Invalid paired device"),
                    QStringLiteral("The other device element has no Element value and cannot be safely updated."));
                return;
            } else {
                char *rawPairedData = hivex_value_value(
                    hive, pairedValue, &type, &length);
                pairedOriginalType = type;
                pairedOriginalData = rawPairedData
                                         ? QByteArray(rawPairedData, static_cast<int>(length))
                                         : QByteArray();
                free(rawPairedData);
                if (pairedOriginalData.isEmpty() ||
                    pairedOriginalType != hive_t_REG_BINARY) {
                    QMessageBox::warning(
                        this, QStringLiteral("Invalid paired device"),
                        QStringLiteral("The other device element is empty and "
                                       "cannot be safely updated."));
                    return;
                }
                pairedDeviceData = selectedDescriptor;
                type = hive_t_REG_BINARY;
            }
        }

        if (deviceSelection == DeviceTabSelection::Ramdisk) {
            const hive_node_h objects =
                findChildNode(hivex_root(hive), QStringLiteral("Objects"));
            const QByteArray optionsName =
                QStringLiteral("{%1}").arg(selectedRamdiskOptionsGuid).toUtf8();
            createdRamdiskOptions =
                objects
                    ? hivex_node_add_child(hive, objects, optionsName.constData())
                    : 0;
            if (!createdRamdiskOptions) {
                QMessageBox::critical(
                    this, QStringLiteral("Ramdisk options failed"),
                    QStringLiteral(
                        "Could not create the WIM/Ramdisk options object."));
                return;
            }

            const auto addOptionsString = [this](hive_node_h parent,
                                                 const QString &id,
                                                 const QString &text) {
                const QByteArray childName = id.toUtf8();
                const hive_node_h element =
                    hivex_node_add_child(hive, parent, childName.constData());
                if (!element)
                    return false;
                QByteArray data;
                for (const QChar character : text) {
                    const quint16 codeUnit = character.unicode();
                    data.append(static_cast<char>(codeUnit & 0xff));
                    data.append(static_cast<char>((codeUnit >> 8) & 0xff));
                }
                data.append('\0');
                data.append('\0');
                QByteArray key = QByteArrayLiteral("Element");
                hive_set_value setValue = {key.data(), hive_t_REG_SZ,
                                           static_cast<size_t>(data.size()),
                                           data.data()};
                if (hivex_node_set_value(hive, element, &setValue, 0) == -1) {
                    hivex_node_delete_child(hive, element);
                    return false;
                }
                return true;
            };
            const auto addOptionsBinary = [this](hive_node_h parent,
                                                 const QString &id,
                                                 const QByteArray &data) {
                const QByteArray childName = id.toUtf8();
                const hive_node_h element =
                    hivex_node_add_child(hive, parent, childName.constData());
                if (!element)
                    return false;
                QByteArray key = QByteArrayLiteral("Element");
                hive_set_value setValue = {key.data(), hive_t_REG_BINARY,
                                           static_cast<size_t>(data.size()),
                                           const_cast<char *>(data.constData())};
                if (hivex_node_set_value(hive, element, &setValue, 0) == -1) {
                    hivex_node_delete_child(hive, element);
                    return false;
                }
                return true;
            };

            const hive_node_h optionsDescription =
                hivex_node_add_child(hive, createdRamdiskOptions, "Description");
            const hive_node_h optionsElements =
                hivex_node_add_child(hive, createdRamdiskOptions, "Elements");
            if (!optionsDescription || !optionsElements) {
                hivex_node_delete_child(hive, createdRamdiskOptions);
                createdRamdiskOptions = 0;
                QMessageBox::critical(
                    this, QStringLiteral("Ramdisk options failed"),
                    QStringLiteral(
                        "Could not initialize the WIM/Ramdisk options object."));
                return;
            }

            QByteArray typeData(4, '\0');
            typeData[0] = static_cast<char>(0x00);
            typeData[1] = static_cast<char>(0x00);
            typeData[2] = static_cast<char>(0x00);
            typeData[3] = static_cast<char>(0x30);
            QByteArray typeKey = QByteArrayLiteral("Type");
            hive_set_value typeValue = {typeKey.data(), hive_t_REG_DWORD,
                                        static_cast<size_t>(typeData.size()),
                                        typeData.data()};
            if (hivex_node_set_value(hive, optionsDescription, &typeValue, 0) ==
                    -1 ||
                !addOptionsString(optionsElements, QStringLiteral("12000004"),
                                  QStringLiteral("Ramdisk Options")) ||
                (!selectedSdiPath.isEmpty() &&
                 (!addOptionsString(optionsElements, QStringLiteral("32000004"),
                                    selectedSdiPath) ||
                  !addOptionsBinary(optionsElements, QStringLiteral("31000003"),
                                    buildBcdRamdiskSdiDeviceDescriptor())))) {
                hivex_node_delete_child(hive, createdRamdiskOptions);
                createdRamdiskOptions = 0;
                QMessageBox::critical(
                    this, QStringLiteral("Ramdisk options failed"),
                    QStringLiteral(
                        "Could not write the WIM/Ramdisk options elements."));
                return;
            }
        }
    } else if (isInheritElement || isRecoverySequenceElement) {
        char *rawData = hivex_value_value(hive, value, &type, &length);
        const QByteArray bytes =
            rawData ? QByteArray(rawData, static_cast<int>(length))
                    : QByteArray();
        free(rawData);

        QString currentReference;
        if (bytes.size() >= 2) {
            for (int index = 0; index + 1 < bytes.size(); index += 2) {
                const ushort codeUnit = static_cast<ushort>(
                    static_cast<unsigned char>(bytes.at(index)) |
                    (static_cast<unsigned char>(bytes.at(index + 1)) << 8));
                if (codeUnit == 0)
                    break;
                currentReference.append(QChar(codeUnit));
            }
        }

        QStringList choices;
        QHash<QString, QString> referenceByChoice;
        const QString targetGroup = isInheritElement
                                        ? QStringLiteral("Inheritable objects")
                                        : QStringLiteral("Application objects");
        QTreeWidgetItem *group = nullptr;
        for (int index = 0; index < bootTree->topLevelItemCount(); ++index) {
            QTreeWidgetItem *candidate = bootTree->topLevelItem(index);
            if (candidate->text(0) == targetGroup) {
                group = candidate;
                break;
            }
        }
        if (group) {
            for (int index = 0; index < group->childCount(); ++index) {
                QTreeWidgetItem *objectItem = group->child(index);
                if (isRecoverySequenceElement &&
                    !objectItem->text(0).contains(QStringLiteral("recovery"),
                                                  Qt::CaseInsensitive))
                    continue;
                const QString guid = objectItem->data(0, Qt::UserRole + 1).toString();
                if (guid.isEmpty())
                    continue;
                const QString choice =
                    QStringLiteral("%1  %2").arg(objectItem->text(0), guid);
                choices.append(choice);
                referenceByChoice.insert(choice, guid);
            }
        }
        if (choices.isEmpty() && isRecoverySequenceElement && group) {
            for (int index = 0; index < group->childCount(); ++index) {
                QTreeWidgetItem *objectItem = group->child(index);
                const QString guid = objectItem->data(0, Qt::UserRole + 1).toString();
                if (guid.isEmpty())
                    continue;
                const QString choice =
                    QStringLiteral("%1  %2").arg(objectItem->text(0), guid);
                choices.append(choice);
                referenceByChoice.insert(choice, guid);
            }
        }
        if (choices.isEmpty()) {
            QMessageBox::warning(
                this, "No matching BCD objects",
                isInheritElement
                    ? "This store has no inheritable objects to choose from."
                    : "This store has no recovery entries to choose from.");
            return;
        }
        choices.sort(Qt::CaseInsensitive);
        int currentIndex = 0;
        for (int index = 0; index < choices.size(); ++index) {
            if (referenceByChoice.value(choices.at(index)) == currentReference) {
                currentIndex = index;
                break;
            }
        }

        const QString selected = QInputDialog::getItem(
            this,
            isInheritElement ? "Choose inherited settings"
                             : "Choose recovery entry",
            isInheritElement ? "Inheritable object:" : "Recovery sequence:",
            choices, currentIndex, false, &accepted);
        if (!accepted)
            return;

        const QString reference = referenceByChoice.value(selected);
        for (const QChar character : reference) {
            const quint16 codeUnit = character.unicode();
            newData.append(static_cast<char>(codeUnit & 0xff));
            newData.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        newData.append('\0');
        newData.append('\0');
    } else if (isBootMenuPolicyElement || isNxPolicyElement ||
               isHypervisorLaunchElement) {
        if (type != hive_t_REG_BINARY || length < sizeof(quint32)) {
            QMessageBox::warning(
                this, "Unsupported policy value",
                "This BCD policy is not stored as a supported binary value.");
            return;
        }

        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length))
                          : QByteArray();
        free(rawData);
        if (newData.size() < static_cast<int>(sizeof(quint32))) {
            QMessageBox::warning(this, "Invalid policy value",
                                 "The BCD policy value is empty.");
            return;
        }

        const quint32 currentValue =
            static_cast<quint32>(static_cast<unsigned char>(newData.at(0))) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(1)))
             << 8) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(2)))
             << 16) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(3)))
             << 24);
        QStringList options;
        QHash<QString, quint32> valueByOption;
        const auto addOption = [&options, &valueByOption](const QString &label,
                                                          quint32 optionValue) {
            options.append(label);
            valueByOption.insert(label, optionValue);
        };
        if (isBootMenuPolicyElement) {
            addOption(QStringLiteral("Legacy"), 0);
            addOption(QStringLiteral("Standard"), 1);
        } else if (isNxPolicyElement) {
            addOption(QStringLiteral("OptIn"), 0);
            addOption(QStringLiteral("OptOut"), 1);
            addOption(QStringLiteral("AlwaysOn"), 2);
            addOption(QStringLiteral("AlwaysOff"), 3);
        } else {
            addOption(QStringLiteral("Off"), 0);
            addOption(QStringLiteral("Auto"), 1);
        }

        int currentIndex = 0;
        for (int index = 0; index < options.size(); ++index) {
            if (valueByOption.value(options.at(index)) == currentValue) {
                currentIndex = index;
                break;
            }
        }
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            QStringLiteral("%1:").arg(selectedItem->text()), options,
            currentIndex, false, &accepted);
        if (!accepted)
            return;

        const quint32 selectedValue = valueByOption.value(selected);
        newData[0] = static_cast<char>(selectedValue & 0xff);
        newData[1] = static_cast<char>((selectedValue >> 8) & 0xff);
        newData[2] = static_cast<char>((selectedValue >> 16) & 0xff);
        newData[3] = static_cast<char>((selectedValue >> 24) & 0xff);
    } else if (isDisplayMessageOverrideElement) {
        if (type != hive_t_REG_BINARY || length < sizeof(quint32)) {
            QMessageBox::warning(
                this, "Unsupported display message value",
                "This setting is not stored as a supported binary value.");
            return;
        }
        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length))
                          : QByteArray();
        free(rawData);
        const quint32 currentValue =
            static_cast<quint32>(static_cast<unsigned char>(newData.at(0))) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(1)))
             << 8) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(2)))
             << 16) |
            (static_cast<quint32>(static_cast<unsigned char>(newData.at(3)))
             << 24);
        const QStringList options = {
            QStringLiteral("None"), QStringLiteral("Recovery"),
            QStringLiteral("Startup Repair"),
            QStringLiteral("Recovery and Startup Repair")};
        const int currentIndex =
            currentValue < static_cast<quint32>(options.size())
                ? static_cast<int>(currentValue)
                : 0;
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            QStringLiteral("%1:").arg(selectedItem->text()), options,
            currentIndex, false, &accepted);
        if (!accepted)
            return;
        const quint32 selectedValue =
            static_cast<quint32>(options.indexOf(selected));
        newData[0] = static_cast<char>(selectedValue & 0xff);
        newData[1] = static_cast<char>((selectedValue >> 8) & 0xff);
        newData[2] = static_cast<char>((selectedValue >> 16) & 0xff);
        newData[3] = static_cast<char>((selectedValue >> 24) & 0xff);
    } else if (isAllowedInMemoryElement) {
        if (type != hive_t_REG_BINARY || length < sizeof(quint32)) {
            QMessageBox::warning(
                this, "Unsupported numeric value",
                "This setting is not stored as a supported binary number.");
            return;
        }
        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length))
                          : QByteArray();
        free(rawData);
        quint64 currentValue = 0;
        const int valueBytes =
            qMin(newData.size(), static_cast<int>(sizeof(quint64)));
        for (int index = 0; index < valueBytes; ++index)
            currentValue |=
                static_cast<quint64>(static_cast<unsigned char>(newData.at(index)))
                << (index * 8);
        bool numberAccepted = false;
        const int selectedValue = QInputDialog::getInt(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            QStringLiteral("Decimal value:"),
            static_cast<int>(qMin(currentValue, quint64(INT_MAX))), 0, INT_MAX, 1,
            &numberAccepted);
        if (!numberAccepted)
            return;
        const quint64 replacement = static_cast<quint64>(selectedValue);
        for (int index = 0; index < valueBytes; ++index)
            newData[index] = static_cast<char>((replacement >> (index * 8)) & 0xff);
    } else if (isIntegerElement) {
        if (length == 0 || length > sizeof(quint64)) {
            QMessageBox::warning(
                this, "Unsupported integer value",
                "This BCD integer does not fit in a supported numeric editor.");
            return;
        }
        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length))
                          : QByteArray();
        free(rawData);
        quint64 currentValue = 0;
        for (int index = 0; index < newData.size(); ++index)
            currentValue |=
                static_cast<quint64>(static_cast<unsigned char>(newData.at(index)))
                << (index * 8);
        const QString entered = QInputDialog::getText(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            "Decimal value:", QLineEdit::Normal, QString::number(currentValue),
            &accepted);
        if (!accepted)
            return;
        bool validNumber = false;
        const quint64 selectedValue =
            entered.trimmed().toULongLong(&validNumber, 10);
        const quint64 maximumValue =
            newData.size() == static_cast<int>(sizeof(quint64))
                ? std::numeric_limits<quint64>::max()
                : (quint64(1) << (newData.size() * 8)) - 1;
        if (!validNumber || selectedValue > maximumValue) {
            QMessageBox::warning(
                this, "Invalid integer",
                "Enter a non-negative decimal value that fits this BCD field.");
            return;
        }
        for (int index = 0; index < newData.size(); ++index)
            newData[index] =
                static_cast<char>((selectedValue >> (index * 8)) & 0xff);
    } else if (isIntegerListElement) {
        char *rawData = hivex_value_value(hive, value, &type, &length);
        newData = rawData ? QByteArray(rawData, static_cast<int>(length))
                          : QByteArray();
        free(rawData);
        if (newData.size() % static_cast<int>(sizeof(quint32)) != 0) {
            QMessageBox::warning(this, "Unsupported integer list",
                                 "This BCD integer list has an unsupported stored "
                                 "format and was left unchanged.");
            return;
        }
        QStringList currentValues;
        for (int offset = 0; offset < newData.size(); offset += 4) {
            const quint32 number =
                static_cast<quint32>(
                    static_cast<unsigned char>(newData.at(offset))) |
                (static_cast<quint32>(
                     static_cast<unsigned char>(newData.at(offset + 1)))
                 << 8) |
                (static_cast<quint32>(
                     static_cast<unsigned char>(newData.at(offset + 2)))
                 << 16) |
                (static_cast<quint32>(
                     static_cast<unsigned char>(newData.at(offset + 3)))
                 << 24);
            currentValues.append(QString::number(number));
        }
        const QString entered = QInputDialog::getText(
            this, QStringLiteral("Edit %1").arg(selectedItem->text()),
            "Decimal values separated by commas:", QLineEdit::Normal,
            currentValues.join(QStringLiteral(", ")), &accepted);
        if (!accepted)
            return;
        newData.clear();
        const QStringList values =
            entered.trimmed().isEmpty()
                ? QStringList()
                : entered.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &valueText : values) {
            bool validNumber = false;
            const quint32 number = valueText.trimmed().toUInt(&validNumber, 10);
            if (!validNumber) {
                QMessageBox::warning(
                    this, "Invalid integer list",
                    "Enter comma-separated non-negative decimal integers.");
                return;
            }
            for (int index = 0; index < 4; ++index)
                newData.append(static_cast<char>((number >> (index * 8)) & 0xff));
        }
    } else if (bcdValueType == 2 || type == hive_t_REG_SZ ||
               type == hive_t_REG_EXPAND_SZ) {
        QString originalText;
        if (type == hive_t_REG_BINARY) {
            char *rawData = hivex_value_value(hive, value, &type, &length);
            const QByteArray bytes =
                rawData ? QByteArray(rawData, static_cast<int>(length))
                        : QByteArray();
            free(rawData);
            for (int index = 0; index + 1 < bytes.size(); index += 2) {
                const ushort codeUnit = static_cast<ushort>(
                    static_cast<unsigned char>(bytes.at(index)) |
                    (static_cast<unsigned char>(bytes.at(index + 1)) << 8));
                if (codeUnit == 0)
                    break;
                originalText.append(QChar(codeUnit));
            }
        } else {
            char *rawText = hivex_value_string(hive, value);
            originalText = rawText ? QString::fromUtf8(rawText) : QString();
            free(rawText);
        }

        const QString entered = QInputDialog::getText(
            this,
            type == hive_t_REG_EXPAND_SZ
                ? "Edit expandable string"
                : QStringLiteral("Edit %1").arg(selectedItem->text()),
            type == hive_t_REG_EXPAND_SZ
                ? "Text (environment variables are preserved):"
                : "Text:",
            QLineEdit::Normal, originalText, &accepted);
        if (!accepted)
            return;

        for (const QChar character : entered) {
            const quint16 codeUnit = character.unicode();
            newData.append(static_cast<char>(codeUnit & 0xff));
            newData.append(static_cast<char>((codeUnit >> 8) & 0xff));
        }
        newData.append('\0');
        newData.append('\0');
    } else {
        const QString windowsSetting = table->item(row, 1)
                                           ? table->item(row, 1)->text()
                                           : QStringLiteral("BCD element");
        QMessageBox::information(
            this, "Friendly editor unavailable",
            QStringLiteral("%1 (%2) does not have a friendly editor yet. Its "
                           "stored data was left unchanged.")
                .arg(windowsSetting, elementId));
        return;
    }

    if (pairedDeviceNode) {
        QByteArray pairedKey = QByteArrayLiteral("Element");
        hive_set_value pairedReplacement = {
            pairedKey.data(), hive_t_REG_BINARY,
            static_cast<size_t>(pairedDeviceData.size()),
            pairedDeviceData.data()
        };
        if (hivex_node_set_value(
                hive, pairedDeviceNode, &pairedReplacement, 0) == -1) {
            if (createdRamdiskOptions)
                hivex_node_delete_child(hive, createdRamdiskOptions);
            QMessageBox::critical(
                this, QStringLiteral("Edit failed"),
                QStringLiteral("Could not update the paired device element."));
            return;
        }
    }

    char *rawKey = hivex_value_key(hive, value);
    hive_set_value replacement = {
        rawKey,
        type,
        static_cast<size_t>(newData.size()),
        newData.data()
    };
    const int result = hivex_node_set_value(hive, node, &replacement, 0);
    free(rawKey);
    if (result == -1) {
        if (pairedDeviceNode) {
            QByteArray pairedKey = QByteArrayLiteral("Element");
            hive_set_value rollback = {
                pairedKey.data(), pairedOriginalType,
                static_cast<size_t>(pairedOriginalData.size()),
                pairedOriginalData.data()
            };
            if (hivex_node_set_value(
                    hive, pairedDeviceNode, &rollback, 0) == -1) {
                QMessageBox::critical(
                    this, QStringLiteral("Rollback failed"),
                    QStringLiteral("The selected device could not be updated and its paired device could not be restored."));
                return;
            }
        }
        if (createdRamdiskOptions)
            hivex_node_delete_child(hive, createdRamdiskOptions);
        QMessageBox::critical(this, "Edit failed", "libhivex could not update this value.");
        return;
    }

    modified = true;
    showBootObjectValues(bootTree->currentItem(), nullptr);
    statusLabel->setText("Unsaved changes. Use Save to write or overwrite the BCD store.");
    updateActions();
}

void MainWindow::saveBcdFileAs() {
    if (!hive || !modified)
        return;

    const QFileInfo source(hivePath);
    const QString suggested = source.absolutePath() + QDir::separator() +
        QStringLiteral("BCD");
    const QString outputPath = QFileDialog::getSaveFileName(
        this, "Save BCD Store", suggested, "BCD stores and registry hives (*)");
    if (outputPath.isEmpty())
        return;
    const bool overwriteSource = QFileInfo(outputPath).absoluteFilePath() == source.absoluteFilePath();
    if (overwriteSource &&
        QMessageBox::warning(this, "Overwrite BCD store",
                             "Replace the currently opened BCD store? This cannot be undone.",
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    QByteArray encodedOutputPath;
    const char *destination = nullptr;
    if (!overwriteSource) {
        encodedOutputPath = outputPath.toUtf8();
        destination = encodedOutputPath.constData();
    }
    if (hivex_commit(hive, destination, 0) == -1) {
        QMessageBox::critical(this, "Save failed", "libhivex could not write the edited hive.");
        return;
    }

    modified = false;
    statusLabel->setText(overwriteSource
        ? QString("Saved changes to the source BCD store: %1").arg(outputPath)
        : QString("Saved edited hive: %1").arg(outputPath));
    updateActions();
}

bool MainWindow::confirmDiscardChanges() {
    if (!modified)
        return true;

    const auto answer = QMessageBox::warning(
        this, "Unsaved changes", "The current hive has unsaved changes.",
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (answer == QMessageBox::Cancel)
        return false;
    if (answer == QMessageBox::Discard)
        return true;

    saveBcdFileAs();
    return !modified;
}

void MainWindow::updateActions() {
    saveButton->setEnabled(hive && modified);
    const int row = modeTabs->currentIndex() == 0 ? bootTable->currentRow() : -1;
    const bool hasEditableValue = row >= 0 && bootTable->item(row, 0) &&
        bootTable->item(row, 0)->data(Qt::UserRole).toULongLong() != 0;
}

static QString bcd_element_name(const QString &id, quint32 objectType) {
    const QString normalized = id.toUpper();
    if (normalized == QStringLiteral("11000001")) return QStringLiteral("Application device");
    if (normalized == QStringLiteral("12000002")) return QStringLiteral("Application path");
    if (normalized == QStringLiteral("12000004")) return QStringLiteral("Description");
    if (normalized == QStringLiteral("12000005")) return QStringLiteral("Locale");
    if (normalized == QStringLiteral("14000006")) return QStringLiteral("Inherit");
    if (normalized == QStringLiteral("14000008")) return QStringLiteral("Recovery sequence");
    if (normalized == QStringLiteral("15000065")) return QStringLiteral("Display message");
    if (normalized == QStringLiteral("15000066")) return QStringLiteral("Display message override");
    if (normalized == QStringLiteral("16000010")) return QStringLiteral("Boot debug");
    if (normalized == QStringLiteral("16000011")) return QStringLiteral("Kernel debug");
    if (normalized == QStringLiteral("16000020")) return QStringLiteral("Emergency Management Services");
    if (normalized == QStringLiteral("16000040")) return QStringLiteral("VGA mode");
    if (normalized == QStringLiteral("16000041")) return QStringLiteral("Boot log");
    if (normalized == QStringLiteral("16000042")) return QStringLiteral("Advanced options");
    if (normalized == QStringLiteral("16000043")) return QStringLiteral("Options edit");
    if (normalized == QStringLiteral("16000044")) return QStringLiteral("FVE boot");
    if (normalized == QStringLiteral("16000045")) return QStringLiteral("Legacy APIC mode");
    if (normalized == QStringLiteral("16000050")) return QStringLiteral("Disable crash auto-reboot");
    if (normalized == QStringLiteral("16000048")) return QStringLiteral("No integrity checks");
    if (normalized == QStringLiteral("16000049")) return QStringLiteral("Test signing");
    if (normalized == QStringLiteral("16000060")) return QStringLiteral("Isolated execution context");
    if (normalized == QStringLiteral("1600007E")) return QStringLiteral("Flight signing");
    if (normalized == QStringLiteral("16000009")) return QStringLiteral("Recovery enabled");
    if (normalized == QStringLiteral("17000077")) return QStringLiteral("Allowed in-memory settings");
    if (normalized == QStringLiteral("21000001")) return QStringLiteral("Device");
    if (normalized == QStringLiteral("21000002")) return QStringLiteral("OS device");
    if (normalized == QStringLiteral("21000026") && objectType == 0x10200004u)
        return QStringLiteral("Resume file device");
    if (normalized == QStringLiteral("22000002")) {
        return objectType == 0x10200004u
            ? QStringLiteral("Resume file path")
            : QStringLiteral("System root");
    }
    if (normalized == QStringLiteral("23000003")) return QStringLiteral("Default boot entry");
    if (normalized == QStringLiteral("23000006")) return QStringLiteral("Resume object");
    if (normalized == QStringLiteral("24000001")) return QStringLiteral("Display order");
    if (normalized == QStringLiteral("24000002")) return QStringLiteral("One-time boot sequence");
    if (normalized == QStringLiteral("24000010")) return QStringLiteral("Tools display order");
    if (normalized == QStringLiteral("25000020")) return QStringLiteral("NX policy");
    if (normalized == QStringLiteral("25000004")) return QStringLiteral("Boot menu timeout");
    if (normalized == QStringLiteral("25000008") || normalized == QStringLiteral("250000C2"))
        return QStringLiteral("Boot menu policy");
    if (normalized == QStringLiteral("250000F0")) return QStringLiteral("Hypervisor launch type");
    if (normalized == QStringLiteral("26000006") && objectType == 0x10200004u)
        return QStringLiteral("Debug option enabled");
    if (normalized == QStringLiteral("26000022") && objectType == 0x10200003u)
        return QStringLiteral("WinPE mode");
    if (normalized == QStringLiteral("31000003")) return QStringLiteral("Ramdisk SDI device");
    if (normalized == QStringLiteral("32000004")) return QStringLiteral("Ramdisk SDI path");
    if (normalized == QStringLiteral("46000010")) return QStringLiteral("Recovery OS");
    if (normalized == QStringLiteral("1600000B")) return QStringLiteral("Bad memory access");
    const QString option = bcdedit_option_name(normalized, objectType);
    return option.isEmpty()
        ? QStringLiteral("Unknown BCD element (%1)").arg(normalized)
        : QStringLiteral("BCD setting: %1").arg(option);
}

static bool is_bcd_boolean_element(const QString &id) {
    const QString typeFamily = id.left(2).toUpper();
    return typeFamily == QStringLiteral("16") ||
        typeFamily == QStringLiteral("26") ||
        typeFamily == QStringLiteral("36") ||
        typeFamily == QStringLiteral("46");
}

static QString bcd_boolean_value_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData)
        return QStringLiteral("(empty)");

    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    QString result;
    if (type == hive_t_REG_BINARY && length == 1 && (bytes[0] == 0 || bytes[0] == 1))
        result = bytes[0] == 0 ? QStringLiteral("No") : QStringLiteral("Yes");
    else
        result = QStringLiteral("Invalid Boolean data (%1)")
            .arg(QString::fromLatin1(QByteArray(rawData, static_cast<int>(length)).toHex(' ')));
    free(rawData);
    return result;
}

static QString bcd_policy_value_text(hive_h *hive, hive_value_h value, const QString &id) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData || type != hive_t_REG_BINARY || length < sizeof(quint32)) {
        free(rawData);
        return QStringLiteral("Unknown policy value");
    }

    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    const quint32 number = static_cast<quint32>(bytes[0]) |
        (static_cast<quint32>(bytes[1]) << 8) |
        (static_cast<quint32>(bytes[2]) << 16) |
        (static_cast<quint32>(bytes[3]) << 24);
    QString result;
    if (id == QStringLiteral("25000008") || id == QStringLiteral("250000C2")) {
        if (number == 0)
            result = QStringLiteral("Legacy");
        else if (number == 1)
            result = QStringLiteral("Standard");
    } else if (id == QStringLiteral("25000020")) {
        if (number == 0)
            result = QStringLiteral("OptIn");
        else if (number == 1)
            result = QStringLiteral("OptOut");
        else if (number == 2)
            result = QStringLiteral("AlwaysOn");
        else if (number == 3)
            result = QStringLiteral("AlwaysOff");
    } else if (id == QStringLiteral("250000F0")) {
        if (number == 0)
            result = QStringLiteral("Off");
        else if (number == 1)
            result = QStringLiteral("Auto");
    }
    free(rawData);
    return result.isEmpty() ? QStringLiteral("Unknown policy value") : result;
}

static QString bcd_display_message_value_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData || type != hive_t_REG_BINARY || length < sizeof(quint32)) {
        free(rawData);
        return QStringLiteral("Unknown display message value");
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    const quint32 number = static_cast<quint32>(bytes[0]) |
        (static_cast<quint32>(bytes[1]) << 8) |
        (static_cast<quint32>(bytes[2]) << 16) |
        (static_cast<quint32>(bytes[3]) << 24);
    free(rawData);
    switch (number) {
    case 0: return QStringLiteral("None");
    case 1: return QStringLiteral("Recovery");
    case 2: return QStringLiteral("Startup Repair");
    case 3: return QStringLiteral("Recovery and Startup Repair");
    default: return QStringLiteral("Unknown display message value");
    }
}

static QString bcd_numeric_value_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData || length == 0) {
        free(rawData);
        return QStringLiteral("Unknown numeric value");
    }
    if (type == hive_t_REG_DWORD) {
        const QString result = QString::number(static_cast<quint32>(hivex_value_dword(hive, value)));
        free(rawData);
        return result;
    }
    if (type == hive_t_REG_QWORD) {
        const QString result = QString::number(static_cast<quint64>(hivex_value_qword(hive, value)));
        free(rawData);
        return result;
    }
    if (type != hive_t_REG_BINARY) {
        free(rawData);
        return QStringLiteral("Unknown numeric value");
    }
    quint64 number = 0;
    const int valueBytes = qMin(length, sizeof(quint64));
    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    for (int index = 0; index < valueBytes; ++index)
        number |= static_cast<quint64>(bytes[index]) << (index * 8);
    free(rawData);
    return QString::number(number);
}

static QString bcd_integer_list_value_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData || type != hive_t_REG_BINARY || length % sizeof(quint32) != 0) {
        free(rawData);
        return QStringLiteral("Unsupported integer-list value");
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    QStringList numbers;
    for (size_t offset = 0; offset < length; offset += sizeof(quint32)) {
        const quint32 number = static_cast<quint32>(bytes[offset]) |
            (static_cast<quint32>(bytes[offset + 1]) << 8) |
            (static_cast<quint32>(bytes[offset + 2]) << 16) |
            (static_cast<quint32>(bytes[offset + 3]) << 24);
        numbers.append(QString::number(number));
    }
    free(rawData);
    return numbers.isEmpty() ? QStringLiteral("Not configured")
                             : numbers.join(QStringLiteral(", "));
}

static QString bcd_string_value_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData)
        return QStringLiteral("(empty)");
    if (type == hive_t_REG_SZ || type == hive_t_REG_EXPAND_SZ) {
        free(rawData);
        char *rawText = hivex_value_string(hive, value);
        const QString text = rawText ? QString::fromUtf8(rawText) : QStringLiteral("(invalid string)");
        free(rawText);
        return text;
    }
    if (type != hive_t_REG_BINARY) {
        free(rawData);
        return value_data_text(hive, value);
    }

    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    QString result;
    for (size_t index = 0; index + 1 < length; index += 2) {
        const ushort codeUnit = static_cast<ushort>(bytes[index] | (bytes[index + 1] << 8));
        if (codeUnit == 0)
            break;
        result.append(QChar(codeUnit));
    }
    free(rawData);
    return result.isEmpty() ? QStringLiteral("(empty string)") : result;
}

static QStringList bcd_reference_values(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData || length < 2) {
        free(rawData);
        return {};
    }

    const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
    QStringList references;
    QString currentReference;
    for (size_t index = 0; index + 1 < length; index += 2) {
        const ushort codeUnit = static_cast<ushort>(bytes[index] | (bytes[index + 1] << 8));
        if (codeUnit == 0) {
            if (!currentReference.isEmpty()) {
                references.append(currentReference);
                currentReference.clear();
            } else if (!references.isEmpty()) {
                break;
            }
        } else {
            currentReference.append(QChar(codeUnit));
        }
    }
    free(rawData);
    if (!currentReference.isEmpty())
        references.append(currentReference);
    return references;
}

static QString bcd_reference_value_text(hive_h *hive, hive_value_h value) {
    const QStringList references = bcd_reference_values(hive, value);
    return references.isEmpty() ? QStringLiteral("Not configured")
                                : references.join(QStringLiteral(", "));
}

static QString bcd_catalog_option_name(const QString &id) {
    static const QHash<QString, QString> optionNames = []() {
        QHash<QString, QString> names;
        QFile catalog(QStringLiteral(":/catalog/bcd-element-options.json"));
        if (!catalog.open(QIODevice::ReadOnly))
            return names;
        const QJsonObject entries = QJsonDocument::fromJson(catalog.readAll()).object();
        for (auto entry = entries.constBegin(); entry != entries.constEnd(); ++entry)
            names.insert(entry.key().toUpper(), entry.value().toString());
        return names;
    }();
    return optionNames.value(id.toUpper());
}

static QString bcdedit_option_name(const QString &id, quint32 objectType) {
    const QString normalized = id.toUpper();
    if (normalized == QStringLiteral("11000001") || normalized == QStringLiteral("21000001"))
        return QStringLiteral("device");
    if (normalized == QStringLiteral("12000002")) return QStringLiteral("path");
    if (normalized == QStringLiteral("12000004")) return QStringLiteral("description");
    if (normalized == QStringLiteral("12000005")) return QStringLiteral("locale");
    if (normalized == QStringLiteral("14000006")) return QStringLiteral("inherit");
    if (normalized == QStringLiteral("14000008")) return QStringLiteral("recoverysequence");
    if (normalized == QStringLiteral("15000065")) return QStringLiteral("displaymessage");
    if (normalized == QStringLiteral("15000066")) return QStringLiteral("displaymessageoverride");
    if (normalized == QStringLiteral("16000010")) return QStringLiteral("bootdebug");
    if (normalized == QStringLiteral("16000011")) return QStringLiteral("debug");
    if (normalized == QStringLiteral("16000020")) return QStringLiteral("ems");
    if (normalized == QStringLiteral("16000040")) return QStringLiteral("vga");
    if (normalized == QStringLiteral("16000041")) return QStringLiteral("bootlog");
    if (normalized == QStringLiteral("16000042")) return QStringLiteral("advancedoptions");
    if (normalized == QStringLiteral("16000043")) return QStringLiteral("optionsedit");
    if (normalized == QStringLiteral("16000044")) return QStringLiteral("fveboot");
    if (normalized == QStringLiteral("16000045")) return QStringLiteral("uselegacyapicmode");
    if (normalized == QStringLiteral("16000050")) return QStringLiteral("disablecrashautoreboot");
    if (normalized == QStringLiteral("16000048")) return QStringLiteral("nointegritychecks");
    if (normalized == QStringLiteral("16000049")) return QStringLiteral("testsigning");
    if (normalized == QStringLiteral("16000060")) return QStringLiteral("isolatedcontext");
    if (normalized == QStringLiteral("1600007E")) return QStringLiteral("flightsigning");
    if (normalized == QStringLiteral("16000009")) return QStringLiteral("recoveryenabled");
    if (normalized == QStringLiteral("17000077")) return QStringLiteral("allowedinmemorysettings");
    if (normalized == QStringLiteral("21000002")) return QStringLiteral("osdevice");
    if (normalized == QStringLiteral("21000026") && objectType == 0x10200004u)
        return QStringLiteral("filedevice");
    if (normalized == QStringLiteral("22000002")) {
        return objectType == 0x10200004u
            ? QStringLiteral("filepath")
            : QStringLiteral("systemroot");
    }
    if (normalized == QStringLiteral("23000003")) return QStringLiteral("default");
    if (normalized == QStringLiteral("23000006")) return QStringLiteral("resumeobject");
    if (normalized == QStringLiteral("24000001")) return QStringLiteral("displayorder");
    if (normalized == QStringLiteral("24000002")) return QStringLiteral("bootsequence");
    if (normalized == QStringLiteral("24000010")) return QStringLiteral("toolsdisplayorder");
    if (normalized == QStringLiteral("25000020")) return QStringLiteral("nx");
    if (normalized == QStringLiteral("25000004")) return QStringLiteral("timeout");
    if (normalized == QStringLiteral("25000008") || normalized == QStringLiteral("250000C2"))
        return QStringLiteral("bootmenupolicy");
    if (normalized == QStringLiteral("250000F0")) return QStringLiteral("hypervisorlaunchtype");
    if (normalized == QStringLiteral("26000006") && objectType == 0x10200004u)
        return QStringLiteral("debugoptionenabled");
    if (normalized == QStringLiteral("26000022") && objectType == 0x10200003u)
        return QStringLiteral("winpe");
    if (normalized == QStringLiteral("31000003")) return QStringLiteral("ramdisksdidevice");
    if (normalized == QStringLiteral("32000004")) return QStringLiteral("ramdisksdipath");
    if (normalized == QStringLiteral("46000010")) return QStringLiteral("recoveryos");
    if (normalized == QStringLiteral("1600000B")) return QStringLiteral("badmemoryaccess");
    return bcd_catalog_option_name(normalized);
}

static QString value_data_text(hive_h *hive, hive_value_h value) {
    hive_type type;
    size_t length = 0;
    char *rawData = hivex_value_value(hive, value, &type, &length);
    if (!rawData)
        return QStringLiteral("(empty)");

    QString result;
    if (type == hive_t_REG_SZ || type == hive_t_REG_EXPAND_SZ) {
        char *text = hivex_value_string(hive, value);
        result = text ? QString::fromUtf8(text) : QStringLiteral("(invalid string)");
        free(text);
    } else if (type == hive_t_REG_DWORD) {
        result = QString::number(static_cast<quint32>(hivex_value_dword(hive, value)));
    } else if (type == hive_t_REG_QWORD) {
        result = QString::number(static_cast<quint64>(hivex_value_qword(hive, value)));
    } else if (type == hive_t_REG_DWORD_BIG_ENDIAN && length >= sizeof(quint32)) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(rawData);
        const quint32 number = (static_cast<quint32>(bytes[0]) << 24) |
            (static_cast<quint32>(bytes[1]) << 16) |
            (static_cast<quint32>(bytes[2]) << 8) |
            static_cast<quint32>(bytes[3]);
        result = QString::number(number);
    } else {
        result = QString::fromLatin1(QByteArray(rawData, static_cast<int>(length)).toHex(' '));
    }
    free(rawData);
    return result;
}