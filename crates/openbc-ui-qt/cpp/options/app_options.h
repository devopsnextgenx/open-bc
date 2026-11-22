// app_options.h
// ---------------------------------------------------------------------------
// AppOptions: the plain-data model behind Tools > Options. One field per
// control on the Options dialog pages (Startup, Tabs, Appearance, Text
// Editing, Next Difference, Backups, File Operations, Archive Types, Commands, Tweaks).
//
// OptionsStore: the single owner of the *committed* options.
//
// PERSISTENCE: Appearance, syntaxMappings, Archive Types, Folder Filters, Folder Compare (file matching) and Binary Compare are saved/loaded (preferences.ini);
// other pages are still in-memory. The dialog edits a copy of AppOptions; OK/Apply hands it to
// OptionsStore::commit(), which persists implemented fields and notifies listeners.
// The persisted profile includes `syntaxMappings`: OptionsStore hands it to
// SyntaxMappingStore (options/syntax_mappings.h), which saves it to preferences.ini, applies it to
// the backend and re-highlights open comparisons. Archive Types settings are consumed by
// JavaDecompilerAdapter at runtime. Listeners (addListener) are where tabs, the theme, backups,
// confirmation prompts, etc. will subscribe to reload when the options change. Per
// ARCHITECTURE.md the UI layer only consumes and emits owned values; nothing
// here blocks or touches the engine/VFS crates.
// ---------------------------------------------------------------------------
#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

#include "options/binary_compare_options.h"
#include "options/match_policy.h"
#include "options/text_editor_selection.h"
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <functional>
#include <utility>
#include <vector>

#include "options/syntax_mappings.h"
#include "style/qt_style.h"

namespace openbc::app {

enum class OpenSessionsIn { NewWindow, NewTab };
enum class QuickCompareMode { Binary, RulesBased };
enum class ThemeChoice { FollowSystem, Light, Dark };
enum class SyncConfirmation { Prompt, YesToAll, NoToAll };

// "Back up abc.txt as:" - the seven naming schemes, plus "in this folder".
enum class BackupNaming {
    TildeInExtension,   // abc.~txt
    TildeAfterName,     // abc.txt~
    AppendBak,          // abc.txt.bak
    TildePrefix,        // ~abc.txt
    ReplaceWithBak,     // abc.bak
    BakBeforeExt,       // abc.bak.txt
    InFolder            // abc.txt in <backupFolder>
};

struct ItemColors {
    QColor text;
    QColor background;
    QColor folderInfo;   // Folder Views only
};

struct ExplorerCommand {
    QString command;
    QString location;   // "Main menu" / "Submenu" / "None"
};

struct CommandBinding {
    QString name;
    QString menu;
    bool inMenu = true;
    bool inToolbar = false;
    QString shortcut;
    QString defaultShortcut;
    QString description;
};

struct FolderFilterPreset {
    QString name;
    QString includeFiles = QStringLiteral("*.*");
    QString excludeFiles;
    QString includeFolders = QStringLiteral("*");
    QString excludeFolders;
    bool builtIn = false;
};

inline QList<FolderFilterPreset> defaultFolderFilterPresets() {
    return {
        {QStringLiteral("Source code"),
         QStringLiteral("*.c;*.cpp;*.h;*.hpp;*.cs;*.java;*.js;*.ts;*.tsx;*.py;*.rs;*.go"),
         {}, QStringLiteral("*"), {}, true},
        {QStringLiteral("Web"), QStringLiteral("*.html;*.htm;*.css;*.js;*.ts;*.json"),
         {}, QStringLiteral("*"), {}, true},
        {QStringLiteral("Exclude VCS folders"), QStringLiteral("*.*"), {},
         QStringLiteral("*"), QStringLiteral(".git;.svn;.hg"), true},
        {QStringLiteral("Exclude build output"), QStringLiteral("*.*"), {},
         QStringLiteral("*"),
         QStringLiteral("node_modules;target;dist;build;bin;obj"), true},
    };
}

struct AppOptions {
    // ---- Startup ----------------------------------------------------------
    QString loadWorkspace;
    QString saveWorkspaceOnExit;
    bool showQuickCompareDialog = true;
    QuickCompareMode quickCompareMode = QuickCompareMode::Binary;
    bool openViewIfFilesDiffer = true;
    bool runClipboardCompareOnStartup = false;
    bool explorerIntegration = true;
    QList<ExplorerCommand> explorerCommands = {
        {"Compare", "Main menu"},          {"Compare Using", "None"},
        {"Compare to Clipboard", "None"},  {"Compare to Registry", "None"},
        {"Sync", "None"},                  {"Merge", "None"},
        {"Create Snapshot", "None"},
    };
    bool hideSelectLeftIfSaved = false;

    // ---- Tabs -------------------------------------------------------------
    OpenSessionsIn openSessionsIn = OpenSessionsIn::NewTab;
    OpenSessionsIn openChildSessionsIn = OpenSessionsIn::NewTab;
    bool openNewTabNextToActive = false;
    bool closingLastTabClosesWindow = true;
    bool warnClosingMultipleTabs = true;
    bool warnClosingMultipleWindows = true;
    bool hideTabBarIfSingleTab = false;
    bool showTabPreviewsInTaskbar = true;

    // ---- Appearance -------------------------------------------------------
    ThemeChoice theme = ThemeChoice::FollowSystem;
    bool previewTheme = false;
    bool useSystemFont = true;
    QString customFont;                 // QFont::toString(); only when !useSystemFont
    bool colorFoldersToReflectContent = true;
    bool useGradientForCenterBackground = true;
    bool useStripes = true;
    // Toolbars of every compare viewer (style/toolbar_style.h): labels under icons on/off, icon size.
    bool toolbarShowLabels = true;
    openbc::ui::toolbar::IconSize toolbarIconSize = openbc::ui::toolbar::IconSize::Large;
    // Key: "<tab>/<item>", e.g. "Folder Views/Same". Missing key = default.
    QMap<QString, ItemColors> colors;

    // ---- Text Editing -----------------------------------------------------
    bool autoIndent = true;
    bool backspaceUnindents = true;
    bool initFindWithCurrentWord = true;
    bool showFilteredLineCounts = true;
    int contextLines = 6;

    // ---- Text Compare (editor implementation) -----------------------------
    // Existing / Virtual / Hybrid, and the Hybrid size threshold (value + KB/MB/GB unit). Applies to
    // comparisons opened after the change; open tabs are never switched under the user.
    text_editor::Settings textEditor;

    // ---- Next Difference --------------------------------------------------
    bool goToFirstDifferenceOnLoad = false;
    bool goToNextDifferenceAfterCopy = false;
    bool limitNextDifferenceFilesToFolder = false;
    bool wrapAroundToFirstDifference = false;
    bool showMessagePanel = true;

    // ---- Backups ----------------------------------------------------------
    bool backupBeforeCopy = false;
    bool backupBeforeSave = false;
    BackupNaming backupNaming = BackupNaming::TildeInExtension;
    QString backupFolder;

    // ---- File Operations --------------------------------------------------
    bool confirmCopy = true;
    bool confirmMove = true;
    bool confirmReplaceReadOnly = true;
    bool confirmReplaceSystem = true;
    bool confirmOverwriteNewer = true;
    bool confirmReplaceDuringMove = true;
    bool confirmContentCompare = true;
    bool confirmDelete = true;
    bool requireExplicitSideInDelete = false;
    bool confirmMerge = true;
    SyncConfirmation syncConfirmation = SyncConfirmation::Prompt;
    bool includeHiddenItemsByDefault = false;

    // ---- Archive Types ---------------------------------------------------
    bool javaDecompilerEnabled = true;
    QString decompilerJarPath;
    QString javaBinPath = QStringLiteral("java");

    // ---- Syntax Highlighting ----------------------------------------------
    // The user's extension / file name -> language rules, on top of the built-in table.
    QList<SyntaxMapping> syntaxMappings;

    // ---- Folder Compare Name Filters --------------------------------------
    QList<FolderFilterPreset> folderFilterPresets = defaultFolderFilterPresets();
    QString defaultFolderFilterPreset;

    // ---- Folder Compare: file matching -------------------------------------
    // true: each file type is compared by size/timestamp or by a hash (matchPolicyConfig);
    // false: only the explicit toolbar toggles decide (older behaviour).
    bool matchByFileType = true;
    // One-line policy (options/match_policy.h). Empty = the built-in defaults (MD5 for binaries,
    // archives and unknown types; size/timestamp for text and source code).
    QString matchPolicyConfig;
    bool ignoreModifyTimestamp = false;
    bool byteForByte = false;

    // ---- Binary Compare (binary_compare_options.h) -----------------------------
    binaryopts::ViewMode binaryViewMode = binaryopts::ViewMode::Summary;
    bool binaryDemangle = true;
    unsigned binaryHideMask = 0;  // binaryopts::kHide* bits; 0 = show every change

    // ---- Commands ---------------------------------------------------------
    bool largeToolbarButtonsWithText = true;
    // Key: view name ("Home", "Folder Compare", ...).
    QMap<QString, QList<CommandBinding>> commandsByView;

    // ---- Tweaks -----------------------------------------------------------
    bool checkForUpdates = true;
    int updateIntervalDays = 7;
    QString lastUpdateCheck = QStringLiteral("Never");
    bool syntaxHighlightOnDiffLines = false;
    bool crosshatchBeyondEndOfFile = true;
    bool rightGutterForLeftEditor = false;
    bool useOrphanColor = false;
    int extraLineSpacingPx = 0;
    int columnLineAt = 0;
    int dimInactivePanePercent = 20;
    bool useDifferentMergeInputFont = false;
    QString mergeInputFont;
    bool beepAfterLongFileOperations = false;

    // Defaults for the Appearance color editor, matching the folder-compare
    // palette in qt_style.h so "reset" shows what the app really uses today.
    // Default colours of one item in `which` (default: the active theme). Straight from the theme
    // tokens (style/theme.h), never from the user's saved overrides.
    static ItemColors defaultColors(const QString& tab, const QString& item,
                                    openbc::ui::Theme which = openbc::ui::theme::current()) {
        using openbc::ui::theme::Token;
        const auto c = [which](Token t) { return openbc::ui::theme::colorFor(t, which); };
        ItemColors out{c(Token::text), c(Token::window), c(Token::folderInfo)};
        if (tab != QLatin1String("Folder Views")) return out;
        if (item == "Same") out.text = c(Token::same);
        else if (item == "Orphan") out.text = c(Token::orphan);
        else if (item == "Older") out.text = c(Token::older);
        else if (item == "Newer") out.text = c(Token::newer);
        else if (item == "Different") out.text = c(Token::different);
        else if (item == "Selection") out.background = c(Token::select);
        return out;
    }

    // `colors` holds OVERRIDES only: an invalid QColor field means "not overridden, follow the theme".
    // (Storing all three fields used to freeze dark-theme defaults into the light theme.)
    ItemColors colorsFor(const QString& tab, const QString& item) const {
        ItemColors out = defaultColors(tab, item);
        const auto it = colors.constFind(tab + "/" + item);
        if (it == colors.constEnd()) return out;
        if (it->text.isValid()) out.text = it->text;
        if (it->background.isValid()) out.background = it->background;
        if (it->folderInfo.isValid()) out.folderInfo = it->folderInfo;
        return out;
    }
};

class OptionsStore {
public:
    using Listener = std::function<void(const AppOptions&)>;

    // `preferences` (preferences.ini) must outlive the store; null = defaults only, nothing saved.
    explicit OptionsStore(QSettings* preferences = nullptr) : preferences_(preferences) { load(); }

    const AppOptions& options() const { return options_; }

    // Called by the dialog on OK / Apply.
    void commit(const AppOptions& next) {
        options_ = next;
        // Saved, applied to the backend and pushed to open editors by the store. Keep the
        // cleaned-up list (unknown languages and duplicate keys dropped) as the committed value.
        SyntaxMappingStore::instance().setMappings(options_.syntaxMappings);
        options_.syntaxMappings = SyntaxMappingStore::instance().mappings();
        persist();
        // Pushed to the backend here so the very next folder comparison uses it.
        matchpolicy::apply(options_.matchByFileType, options_.matchPolicyConfig);
        for (const auto& listener : listeners_) listener(options_);
    }

    // Subscribe to "options changed" (theme, fonts, colours, ...). Called after every commit.
    void addListener(Listener listener) { listeners_.push_back(std::move(listener)); }

    // Appearance > Preview: the dialog asks the app to show a theme without committing it.
    // Pass the committed theme to revert. Set by the app (main_window.h).
    std::function<void(ThemeChoice)> previewTheme;

    // Reads the saved profile from preferences.ini; missing keys keep the AppOptions{} defaults.
    // Appearance, Syntax Highlighting, Archive Types, and Folder Filters are persisted.
    void load() {
        options_ = AppOptions{};
        options_.syntaxMappings = SyntaxMappingStore::instance().mappings();
        if (!preferences_) return;
        QSettings& p = *preferences_;
        if (p.contains("appearance/theme")) {
            options_.theme = static_cast<ThemeChoice>(qBound(0, p.value("appearance/theme").toInt(), 2));
        } else if (p.contains("theme/dark")) {   // before Options existed: View > Dark Theme
            options_.theme = p.value("theme/dark").toBool() ? ThemeChoice::Dark : ThemeChoice::Light;
        }
        {   // Text Compare editor selection. Anything out of range (hand-edited ini, future versions)
            // falls back to the defaults instead of disabling the feature.
            text_editor::Settings t;
            t.mode = static_cast<text_editor::Mode>(p.value("textCompare/editorMode", static_cast<int>(t.mode)).toInt());
            bool ok = false;
            const qulonglong v = p.value("textCompare/thresholdValue", static_cast<qulonglong>(t.thresholdValue)).toULongLong(&ok);
            t.thresholdValue = ok ? static_cast<std::uint64_t>(v) : 0;   // 0 is invalid -> sanitized to default
            t.thresholdUnit = static_cast<text_editor::Unit>(p.value("textCompare/thresholdUnit", static_cast<int>(t.thresholdUnit)).toInt());
            options_.textEditor = text_editor::sanitized(t);
        }
        options_.useSystemFont = p.value("appearance/useDefaultFont", options_.useSystemFont).toBool();
        options_.customFont = p.value("appearance/customFont").toString();
        options_.colorFoldersToReflectContent =
            p.value("appearance/colorFolders", options_.colorFoldersToReflectContent).toBool();
        options_.useGradientForCenterBackground =
            p.value("appearance/gradientCenter", options_.useGradientForCenterBackground).toBool();
        options_.useStripes = p.value("appearance/stripes", options_.useStripes).toBool();
        options_.toolbarShowLabels = p.value("appearance/toolbarLabels", options_.toolbarShowLabels).toBool();
        options_.toolbarIconSize = p.value("appearance/toolbarIconSize", 1).toInt() == 0
                                       ? openbc::ui::toolbar::IconSize::Small
                                       : openbc::ui::toolbar::IconSize::Large;
        const QJsonObject colors =
            QJsonDocument::fromJson(p.value("appearance/colors").toString().toUtf8()).object();
        for (auto it = colors.begin(); it != colors.end(); ++it) {
            const QJsonObject o = it.value().toObject();
            ItemColors c;
            c.text = QColor(o.value("text").toString());
            c.background = QColor(o.value("background").toString());
            c.folderInfo = QColor(o.value("info").toString());
            // Older versions saved all three fields, i.e. the DARK defaults for the ones the user never
            // touched. Drop those so they follow the theme again.
            const int slash = it.key().indexOf('/');
            const ItemColors dark = AppOptions::defaultColors(it.key().left(slash), it.key().mid(slash + 1),
                                                  openbc::ui::Theme::Dark);
            if (c.text == dark.text) c.text = QColor();
            if (c.background == dark.background) c.background = QColor();
            if (c.folderInfo == dark.folderInfo) c.folderInfo = QColor();
            if (c.text.isValid() || c.background.isValid() || c.folderInfo.isValid())
                options_.colors.insert(it.key(), c);
        }
        const QJsonArray filterPresets =
            QJsonDocument::fromJson(p.value("folderFilters/presets").toString().toUtf8())
                .array();
        if (!filterPresets.isEmpty()) {
            const QList<FolderFilterPreset> builtInPresets =
                defaultFolderFilterPresets();
            options_.folderFilterPresets.clear();
            for (const QJsonValue& value : filterPresets) {
                const QJsonObject preset = value.toObject();
                const QString name = preset.value("name").toString().trimmed();
                if (name.isEmpty())
                    continue;
                const bool duplicate = std::any_of(
                    options_.folderFilterPresets.cbegin(),
                    options_.folderFilterPresets.cend(),
                    [&name](const FolderFilterPreset& existing) {
                        return existing.name.compare(name, Qt::CaseInsensitive) == 0;
                    });
                if (duplicate)
                    continue;
                bool builtIn = preset.value("builtIn").toBool(false);
                if (!preset.contains("builtIn")) {
                    builtIn = std::any_of(
                        builtInPresets.cbegin(), builtInPresets.cend(),
                        [&name](const FolderFilterPreset& value) {
                            return value.name == name;
                        });
                }
                options_.folderFilterPresets.append(
                    {name, preset.value("includeFiles").toString(QStringLiteral("*.*")),
                     preset.value("excludeFiles").toString(),
                     preset.value("includeFolders").toString(QStringLiteral("*")),
                     preset.value("excludeFolders").toString(), builtIn});
            }
            if (options_.folderFilterPresets.isEmpty())
                options_.folderFilterPresets = defaultFolderFilterPresets();
        }
        options_.defaultFolderFilterPreset =
            p.value("folderFilters/defaultPreset").toString();
        if (std::none_of(options_.folderFilterPresets.cbegin(),
                         options_.folderFilterPresets.cend(),
                         [this](const FolderFilterPreset& preset) {
                             return preset.name ==
                                    options_.defaultFolderFilterPreset;
                         }))
            options_.defaultFolderFilterPreset.clear();
        options_.javaDecompilerEnabled =
            p.value("ArchiveTypes/JavaDecompilerEnabled", options_.javaDecompilerEnabled).toBool();
        options_.decompilerJarPath = p.value("ArchiveTypes/DecompilerJarPath").toString();
        options_.javaBinPath =
            p.value("ArchiveTypes/JavaBinPath", options_.javaBinPath).toString();
        options_.matchByFileType = p.value("folderCompare/matchByFileType", options_.matchByFileType).toBool();
        options_.matchPolicyConfig = p.value("folderCompare/matchPolicy").toString();
        options_.ignoreModifyTimestamp = p.value("folderCompare/ignoreModifyTimestamp", options_.ignoreModifyTimestamp).toBool();
        options_.byteForByte = p.value("folderCompare/byteForByte", options_.byteForByte).toBool();
        matchpolicy::apply(options_.matchByFileType, options_.matchPolicyConfig);
        options_.binaryViewMode = binaryopts::viewMode(&p);
        options_.binaryDemangle = binaryopts::demangle(&p);
        options_.binaryHideMask = binaryopts::filters(&p);
    }

    // Writes the saved profile to preferences.ini.
    void persist() {
        if (!preferences_) return;
        QSettings& p = *preferences_;
        {
            const text_editor::Settings t = text_editor::sanitized(options_.textEditor);
            p.setValue("textCompare/editorMode", static_cast<int>(t.mode));
            p.setValue("textCompare/thresholdValue", static_cast<qulonglong>(t.thresholdValue));
            p.setValue("textCompare/thresholdUnit", static_cast<int>(t.thresholdUnit));
        }
        p.setValue("appearance/theme", static_cast<int>(options_.theme));
        p.setValue("appearance/useDefaultFont", options_.useSystemFont);
        p.setValue("appearance/customFont", options_.customFont);
        p.setValue("appearance/colorFolders", options_.colorFoldersToReflectContent);
        p.setValue("appearance/gradientCenter", options_.useGradientForCenterBackground);
        p.setValue("appearance/stripes", options_.useStripes);
        p.setValue("appearance/toolbarLabels", options_.toolbarShowLabels);
        p.setValue("appearance/toolbarIconSize",
                   options_.toolbarIconSize == openbc::ui::toolbar::IconSize::Small ? 0 : 1);
        p.setValue("ArchiveTypes/JavaDecompilerEnabled", options_.javaDecompilerEnabled);
        p.setValue("ArchiveTypes/DecompilerJarPath", options_.decompilerJarPath);
        p.setValue("ArchiveTypes/JavaBinPath", options_.javaBinPath);
        QJsonObject colors;
        for (auto it = options_.colors.constBegin(); it != options_.colors.constEnd(); ++it) {
            const auto field = [](const QColor& c) { return c.isValid() ? c.name(QColor::HexArgb) : QString(); };
            colors.insert(it.key(), QJsonObject{{"text", field(it.value().text)},
                                                {"background", field(it.value().background)},
                                                {"info", field(it.value().folderInfo)}});
        }
        p.setValue("appearance/colors",
                   QString::fromUtf8(QJsonDocument(colors).toJson(QJsonDocument::Compact)));
        QJsonArray filterPresets;
        for (const FolderFilterPreset& preset : options_.folderFilterPresets) {
            filterPresets.append(QJsonObject{
                {"name", preset.name},
                {"includeFiles", preset.includeFiles},
                {"excludeFiles", preset.excludeFiles},
                {"includeFolders", preset.includeFolders},
                {"excludeFolders", preset.excludeFolders},
                {"builtIn", preset.builtIn},
            });
        }
        p.setValue("folderFilters/presets",
                   QString::fromUtf8(QJsonDocument(filterPresets).toJson(QJsonDocument::Compact)));
        p.setValue("folderFilters/defaultPreset", options_.defaultFolderFilterPreset);
        p.setValue("folderCompare/matchByFileType", options_.matchByFileType);
        p.setValue("folderCompare/matchPolicy", options_.matchPolicyConfig);
        p.setValue("folderCompare/ignoreModifyTimestamp", options_.ignoreModifyTimestamp);
        p.setValue("folderCompare/byteForByte", options_.byteForByte);
        binaryopts::setViewMode(&p, options_.binaryViewMode);
        binaryopts::setDemangle(&p, options_.binaryDemangle);
        binaryopts::setFilters(&p, options_.binaryHideMask);
        p.remove("theme/dark");   // superseded by appearance/theme
        p.sync();
    }

private:
    QSettings* preferences_ = nullptr;
    AppOptions options_;
    std::vector<Listener> listeners_;
};

}  // namespace openbc::app
