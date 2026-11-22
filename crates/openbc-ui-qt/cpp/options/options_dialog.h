// options_dialog.h
// ---------------------------------------------------------------------------
// OptionsDialog: Tools > Options. A searchable page list on the left and a
// stacked settings page on the right, with OK / Cancel / Apply.
//
// Pages: Startup, Tabs, Appearance, Text Editing, Text Compare, Syntax Highlighting, Next Difference, Backups,
// File Operations, Archive Types, Commands, Open With, Tweaks.
// The page list is grouped by completion status (options/options_status.h): IMPLEMENTED, IN PROGRESS
// and PENDING, with a separator row per group and a banner on every unfinished page. Open With
// has no design yet - it is a placeholder. Progress is documented in
// crates/openbc-ui-qt/cpp/options/options.md.
//
// Editing model: the dialog works on a private copy of AppOptions (`draft_`).
// Every control writes straight into that copy through the small bind helpers
// below. OK/Apply pass the copy to OptionsStore::commit(); Cancel just drops
// it. So the committed options are never half-edited.
//
// Like the other dialogs in this tree it is header-only and uses lambdas
// instead of Q_OBJECT slots.
// ---------------------------------------------------------------------------
#pragma once

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCompleter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFont>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QMessageBox>
#include <QSizeGrip>
#include <QWindow>
#include <QFontDialog>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QVariant>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include "options/app_options.h"
#include "options/match_policy.h"
#include "options/options_status.h"
#include "options/options_icons.h"
#include "options/text_font.h"
#include "common/java_decompiler_adapter.h"
#include "i18n/i18n.h"

namespace openbc::app {

// A button that shows a color swatch + hex and opens QColorDialog on click.
class OptionsColorButton : public QPushButton {
public:
    std::function<void(const QColor&)> onChanged;

    explicit OptionsColorButton(QWidget* parent = nullptr) : QPushButton(parent) {
        setMinimumWidth(150);
        connect(this, &QPushButton::clicked, this, [this]() {
            const QColor picked = QColorDialog::getColor(color_, this, "Select Color");
            if (!picked.isValid()) return;
            setColor(picked);
            if (onChanged) onChanged(picked);
        });
    }

    void setColor(const QColor& color) {
        color_ = color;
        QPixmap swatch(96, 12);
        swatch.fill(color);
        setIcon(QIcon(swatch));
        setIconSize(swatch.size());
        setText(color.name().toUpper());
    }

private:
    QColor color_;
};

// Title strip of the frameless Options window: dragging it moves the window.
class OptionsTitleBar : public QLabel {
public:
    explicit OptionsTitleBar(const QString& text, QWidget* parent = nullptr) : QLabel(text, parent) {
        QFont f = font();
        f.setBold(true);
        f.setPointSizeF(f.pointSizeF() * 1.1);
        setFont(f);
        setContentsMargins(4, 2, 4, 6);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && window()->windowHandle()) {
            window()->windowHandle()->startSystemMove();
            event->accept();
            return;
        }
        QLabel::mousePressEvent(event);
    }
};

class OptionsDialog : public QDialog {
public:
    explicit OptionsDialog(OptionsStore& store, QWidget* parent = nullptr)
        : QDialog(parent), store_(store), draft_(store.options()) {
        setWindowTitle(::openbc::i18n::t("common.options"));
        setObjectName("optionsDialog");
        setStyleSheet("QDialog#optionsDialog { background: transparent; }");   // the card paints the frame
        resize(820, 680);

        // Same look as the "new release" card on Home: blue 2px border, rounded corners and a soft
        // drop shadow. A frameless translucent window is the only way to get a shadow around a
        // dialog (the native frame has none on a dark theme), so the card draws the frame itself.
        setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_TranslucentBackground);
        auto* frameLayout = new QVBoxLayout(this);
        frameLayout->setContentsMargins(18, 14, 18, 22);   // room for the shadow
        auto* card = new QFrame(this);
        card->setObjectName("optionsCard");
        card->setFrameShape(QFrame::NoFrame);
        card->setAutoFillBackground(true);
        card->setStyleSheet(
            "QFrame#optionsCard { background: palette(window); border: 2px solid #2f6db5; border-radius: 6px; }");
        auto* shadow = new QGraphicsDropShadowEffect(card);
        shadow->setBlurRadius(22);
        shadow->setOffset(0, 4);
        shadow->setColor(QColor(0, 0, 0, 140));
        card->setGraphicsEffect(shadow);
        frameLayout->addWidget(card);

        auto* root = new QVBoxLayout(card);
        root->setContentsMargins(10, 8, 10, 8);
        root->addWidget(new OptionsTitleBar("Options", card));
        auto* body = new QHBoxLayout;
        root->addLayout(body, 1);

        auto* nav = new QVBoxLayout;
        search_ = new QLineEdit(this);
        search_->setPlaceholderText(::openbc::i18n::t("common.search_options"));
        search_->setClearButtonEnabled(true);
        nav->addWidget(search_);
        pages_ = new QListWidget(this);
        pages_->setObjectName("optionsNav");
        pages_->setFixedWidth(200);
        pages_->setIconSize(QSize(20, 20));
        pages_->setFrameShape(QFrame::NoFrame);
        pages_->setStyleSheet(
            "QListWidget#optionsNav { background: palette(window); outline: 0; }"
            "QListWidget#optionsNav::item { padding: 7px 10px; }"
            "QListWidget#optionsNav::item:selected { background: palette(highlight);"
            " color: palette(highlighted-text); }");
        nav->addWidget(pages_, 1);
        body->addLayout(nav);

        stack_ = new QStackedWidget(this);
        body->addWidget(stack_, 1);

        // Build every page, then list them grouped by completion status (options_status.h):
        // IMPLEMENTED, IN PROGRESS, PENDING - each group starts with a separator row.
        const std::vector<std::pair<QString, QWidget*>> built = {
            {"Startup", buildStartup()},
            {"Tabs", buildTabs()},
            {"Appearance", buildAppearance()},
            {"Text Editing", buildTextEditing()},
            {"Text Compare", buildTextCompare()},
            {"Syntax Highlighting", buildSyntaxHighlighting()},
            {"Next Difference", buildNextDifference()},
            {"Backups", buildBackups()},
            {"File Operations", buildFileOperations()},
            {"Archive Types", buildArchiveTypes()},
            {"Folder Compare", buildFolderCompare()},
            {"Folder Filters", buildFolderFilters()},
            {"Binary Compare", buildBinaryCompare()},
            {"Commands", buildCommands()},
            {"Open With", buildPlaceholder("Open With")},
            {"Tweaks", buildTweaks()},
        };
        using options_status::Status;
        for (const Status group : {Status::Implemented, Status::InProgress, Status::Pending}) {
            bool headerAdded = false;
            for (const auto& [title, content] : built) {
                if (options_status::statusOf(title.toStdString()) != group) continue;
                if (!headerAdded) {
                    addGroupHeader(group);
                    headerAdded = true;
                }
                addPage(title, content);
            }
        }

        buttons_ = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply, this);
        apply_ = buttons_->button(QDialogButtonBox::Apply);
        apply_->setEnabled(false);
        auto* buttonRow = new QHBoxLayout;
        buttonRow->addWidget(buttons_, 1);
        buttonRow->addWidget(new QSizeGrip(card), 0, Qt::AlignBottom | Qt::AlignRight);
        root->addLayout(buttonRow);

        // Rows are not stack indexes any more (group headers sit in between): each page row
        // carries its stack index in Qt::UserRole, header rows carry none.
        connect(pages_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* current, QListWidgetItem*) {
            if (!current) return;
            const QVariant index = current->data(Qt::UserRole);
            if (index.isValid()) stack_->setCurrentIndex(index.toInt());
        });
        connect(search_, &QLineEdit::textChanged, this, [this](const QString& t) { filterPages(t); });
        connect(buttons_, &QDialogButtonBox::accepted, this, [this]() { commit(); accept(); });
        connect(buttons_, &QDialogButtonBox::rejected, this, [this]() { reject(); });
        connect(apply_, &QPushButton::clicked, this, [this]() { commit(); });
        // Closing without OK (Cancel, Esc) drops a theme that was only being previewed.
        connect(this, &QDialog::rejected, this, [this]() { revertThemePreview(); });

        for (int i = 0; i < pages_->count(); ++i) {  // first real page, never a group header
            if (pages_->item(i)->data(Qt::UserRole).isValid()) {
                pages_->setCurrentRow(i);
                break;
            }
        }
    }

    // Opens the dialog modally; true when the user pressed OK.
    // `page` (optional) is the title of the page to open on, e.g. "Folder Compare".
    static bool edit(OptionsStore& store, QWidget* parent, const QString& page = QString()) {
        OptionsDialog dialog(store, parent);
        if (!page.isEmpty()) dialog.showPage(page);
        return dialog.exec() == QDialog::Accepted;
    }

    void showPage(const QString& title) {
        for (int i = 0; i < pages_->count(); ++i) {
            QListWidgetItem* item = pages_->item(i);
            if (item->data(Qt::UserRole).isValid() && item->text() == title) {
                pages_->setCurrentRow(i);
                return;
            }
        }
    }

private:
    // ---- plumbing ---------------------------------------------------------
    void markDirty() {
        apply_->setText(::openbc::i18n::t("common.apply"));
        apply_->setEnabled(true);
    }

    // Appearance > Preview: show the draft theme now, or fall back to the committed one.
    void previewDraftTheme() {
        if (store_.previewTheme) store_.previewTheme(draft_.previewTheme ? draft_.theme : store_.options().theme);
    }
    void revertThemePreview() {
        if (store_.previewTheme) store_.previewTheme(store_.options().theme);
    }

    void commit() {
        store_.commit(draft_);
        apply_->setEnabled(false);
        apply_->setText(::openbc::i18n::t("options.applied"));  // greyed out + label = visible confirmation
    }

    // Separator row that starts a status group. Not selectable, so keyboard and mouse skip it.
    void addGroupHeader(options_status::Status status) {
        auto* header = new QListWidgetItem(QString::fromLatin1(options_status::groupLabel(status)));
        header->setFlags(Qt::ItemIsEnabled);
        QFont f = header->font();
        f.setBold(true);
        if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.85);
        header->setFont(f);
        header->setForeground(palette().color(QPalette::PlaceholderText));
        header->setSizeHint(QSize(0, 30));
        pages_->addItem(header);
    }

    void addPage(const QString& title, QWidget* content) {
        // Everything the search box can match on this page (collected before the status banner
        // is added, so searching "progress" does not match every unfinished page).
        QStringList words{title};
        for (auto* b : content->findChildren<QAbstractButton*>()) words << b->text();
        for (auto* l : content->findChildren<QLabel*>()) words << l->text();
        for (auto* g : content->findChildren<QGroupBox*>()) words << g->title();

        const options_status::PageStatus* status = options_status::find(title.toStdString());
        const bool finished = status && status->status == options_status::Status::Implemented;
        if (!finished) {
            // Say so on the page itself, not only in the list.
            auto* banner = new QLabel(status ? QString::fromUtf8(status->note) : ::openbc::i18n::t("common.pending_not_designed_yet"));
            banner->setWordWrap(true);
            banner->setStyleSheet(
                "QLabel { background: palette(alternate-base); border: 1px solid palette(mid);"
                " border-radius: 4px; padding: 6px 8px; }");
            if (auto* box = qobject_cast<QVBoxLayout*>(content->layout())) box->insertWidget(0, banner);
        }

        auto* scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(content);
        const int stackIndex = stack_->addWidget(scroll);
        auto* item = new QListWidgetItem(options_icons::forPage(title), title);
        item->setData(Qt::UserRole, stackIndex);
        if (status) item->setToolTip(QString::fromUtf8(status->note));
        if (status && status->status == options_status::Status::Pending)
            item->setForeground(palette().color(QPalette::PlaceholderText));
        pages_->addItem(item);

        searchText_.push_back(words.join('\n').remove('&').toLower());  // indexed by stack index
    }

    void filterPages(const QString& needle) {
        const QString n = needle.trimmed().toLower();
        QListWidgetItem* firstVisible = nullptr;
        QListWidgetItem* header = nullptr;
        bool headerHasVisible = false;
        auto closeGroup = [&]() {
            if (header) header->setHidden(!headerHasVisible);  // an empty group hides its separator too
        };
        for (int i = 0; i < pages_->count(); ++i) {
            QListWidgetItem* item = pages_->item(i);
            const QVariant index = item->data(Qt::UserRole);
            if (!index.isValid()) {
                closeGroup();
                header = item;
                headerHasVisible = false;
                continue;
            }
            const bool match = n.isEmpty() || searchText_[static_cast<size_t>(index.toInt())].contains(n);
            item->setHidden(!match);
            if (match) {
                headerHasVisible = true;
                if (!firstVisible) firstVisible = item;
            }
        }
        closeGroup();
        if (firstVisible && pages_->currentItem() && pages_->currentItem()->isHidden())
            pages_->setCurrentItem(firstVisible);
    }

    static QLabel* heading(const QString& text) {
        auto* label = new QLabel(text);
        QFont f = label->font();
        f.setBold(true);
        if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 1.4);
        label->setFont(f);
        return label;
    }

    static QHBoxLayout* indented(QWidget* widget) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(22, 0, 0, 0);
        row->addWidget(widget);
        row->addStretch(1);
        return row;
    }

    static QFrame* rule() {
        auto* line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        line->setFrameShadow(QFrame::Plain);
        return line;
    }

    static QLabel* note(const QString& text) {
        auto* label = new QLabel(text);
        label->setWordWrap(true);
        return label;
    }

    static QWidget* pageShell(QVBoxLayout** layoutOut) {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(14, 8, 14, 8);
        layout->setSpacing(7);
        *layoutOut = layout;
        return page;
    }

    // ---- bind helpers: widget <-> a field inside draft_ -------------------
    QCheckBox* check(const QString& text, bool* field) {
        auto* box = new QCheckBox(text);
        box->setChecked(*field);
        connect(box, &QCheckBox::toggled, this, [this, field](bool on) {
            *field = on;
            markDirty();
        });
        return box;
    }

    template <typename Enum>
    QRadioButton* radio(const QString& text, Enum* field, Enum value, QButtonGroup* group) {
        auto* button = new QRadioButton(text);
        group->addButton(button);
        button->setChecked(*field == value);
        connect(button, &QRadioButton::toggled, this, [this, field, value](bool on) {
            if (!on) return;
            *field = value;
            markDirty();
        });
        return button;
    }

    QSpinBox* spin(int* field, int minimum, int maximum, const QString& suffix = QString()) {
        auto* box = new QSpinBox;
        box->setRange(minimum, maximum);
        box->setSuffix(suffix);
        box->setValue(*field);
        connect(box, qOverload<int>(&QSpinBox::valueChanged), this, [this, field](int v) {
            *field = v;
            markDirty();
        });
        return box;
    }

    QComboBox* stringCombo(QString* field, bool editable) {
        auto* combo = new QComboBox;
        combo->setEditable(editable);
        combo->setMinimumWidth(220);
        combo->setCurrentText(*field);
        connect(combo, &QComboBox::currentTextChanged, this, [this, field](const QString& t) {
            *field = t;
            markDirty();
        });
        return combo;
    }

    // "Font..." button that stores QFont::toString() in `field`.
    QPushButton* fontButton(QString* field) {
        auto* button = new QPushButton(::openbc::i18n::t("common.font"));
        connect(button, &QPushButton::clicked, this, [this, field]() {
            QFont current;
            if (!field->isEmpty()) current.fromString(*field);
            bool ok = false;
            const QFont chosen = QFontDialog::getFont(&ok, current, this);
            if (!ok) return;
            *field = chosen.toString();
            markDirty();
        });
        return button;
    }

    // ---- Startup ----------------------------------------------------------
    QWidget* buildStartup() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.startup")));

        auto* row = new QHBoxLayout;
        auto* loadCol = new QVBoxLayout;
        loadCol->addWidget(new QLabel(::openbc::i18n::t("common.load_workspace")));
        loadCol->addWidget(stringCombo(&draft_.loadWorkspace, false));
        auto* saveCol = new QVBoxLayout;
        saveCol->addWidget(new QLabel(::openbc::i18n::t("common.on_exit_save_workspace_as")));
        saveCol->addWidget(stringCombo(&draft_.saveWorkspaceOnExit, true));
        row->addLayout(loadCol, 1);
        row->addLayout(saveCol, 1);
        v->addLayout(row);

        auto* quick = check(::openbc::i18n::t("common.when_starting_with_file_comparison_show"),
                            &draft_.showQuickCompareDialog);
        v->addWidget(quick);
        auto* group = new QButtonGroup(this);
        auto* binary = radio(::openbc::i18n::t("common.binary_quick_compare"), &draft_.quickCompareMode,
                             QuickCompareMode::Binary, group);
        auto* rules = radio(::openbc::i18n::t("common.rules_based_quick_compare"), &draft_.quickCompareMode,
                            QuickCompareMode::RulesBased, group);
        auto* openView = check(::openbc::i18n::t("common.open_view_automatically_if_files_are"),
                               &draft_.openViewIfFilesDiffer);
        for (QWidget* w : {static_cast<QWidget*>(binary), static_cast<QWidget*>(rules),
                           static_cast<QWidget*>(openView)}) {
            v->addLayout(indented(w));
            w->setEnabled(quick->isChecked());
            connect(quick, &QCheckBox::toggled, w, &QWidget::setEnabled);
        }

        v->addWidget(rule());
        v->addWidget(heading(::openbc::i18n::t("common.clipboard_compare")));
        v->addWidget(check(::openbc::i18n::t("common.run_clipboard_compare_on_windows_startup"),
                           &draft_.runClipboardCompareOnStartup));

        v->addWidget(rule());
        v->addWidget(heading(::openbc::i18n::t("common.explorer_integration")));
        auto* integrate = check(::openbc::i18n::t("common.include_openbc_in_explorer_context_menu"), &draft_.explorerIntegration);
        v->addWidget(integrate);

        auto* table = new QTableWidget(draft_.explorerCommands.size(), 2);
        table->setHorizontalHeaderLabels({"Command", "Location"});
        table->verticalHeader()->hide();
        table->horizontalHeader()->setStretchLastSection(true);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setFixedHeight(150);
        for (int i = 0; i < draft_.explorerCommands.size(); ++i) {
            auto* name = new QTableWidgetItem(draft_.explorerCommands[i].command);
            name->setFlags(name->flags() & ~Qt::ItemIsEditable);
            table->setItem(i, 0, name);
            auto* where = new QComboBox;
            where->addItems({"Main menu", "Submenu", "None"});
            where->setCurrentText(draft_.explorerCommands[i].location);
            table->setCellWidget(i, 1, where);
            connect(where, &QComboBox::currentTextChanged, this, [this, i](const QString& t) {
                draft_.explorerCommands[i].location = t;
                markDirty();
            });
        }
        table->setColumnWidth(0, 220);
        v->addWidget(table);
        auto* hideLeft = check(::openbc::i18n::t("common.hide_select_left_if_there_is"),
                               &draft_.hideSelectLeftIfSaved);
        v->addWidget(hideLeft);
        for (QWidget* w : {static_cast<QWidget*>(table), static_cast<QWidget*>(hideLeft)}) {
            w->setEnabled(integrate->isChecked());
            connect(integrate, &QCheckBox::toggled, w, &QWidget::setEnabled);
        }
        v->addStretch(1);
        return page;
    }

    // ---- Tabs -------------------------------------------------------------
    QWidget* buildTabs() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.tabs")));

        auto openIn = [&](const QString& title, OpenSessionsIn* field) {
            v->addWidget(new QLabel(title));
            auto* group = new QButtonGroup(this);
            v->addWidget(radio(::openbc::i18n::t("common.a_new_window"), field, OpenSessionsIn::NewWindow, group));
            v->addWidget(radio(::openbc::i18n::t("common.a_new_tab"), field, OpenSessionsIn::NewTab, group));
        };
        openIn(::openbc::i18n::t("common.open_sessions_in"), &draft_.openSessionsIn);
        openIn(::openbc::i18n::t("common.open_child_sessions_in"), &draft_.openChildSessionsIn);

        v->addWidget(check(::openbc::i18n::t("common.open_new_tab_next_to_active"), &draft_.openNewTabNextToActive));
        v->addWidget(check(::openbc::i18n::t("common.closing_last_remaining_tab_closes_the"),
                           &draft_.closingLastTabClosesWindow));
        v->addWidget(check(::openbc::i18n::t("common.warn_when_closing_multiple_tabs"), &draft_.warnClosingMultipleTabs));
        v->addWidget(check(::openbc::i18n::t("common.warn_when_closing_multiple_windows"), &draft_.warnClosingMultipleWindows));
        v->addWidget(check(::openbc::i18n::t("common.hide_tab_bar_if_single_tab"), &draft_.hideTabBarIfSingleTab));
        v->addWidget(check(::openbc::i18n::t("common.show_previews_for_individual_tabs_in"),
                           &draft_.showTabPreviewsInTaskbar));
        v->addSpacing(8);
        v->addWidget(note(::openbc::i18n::t("common.for_settings_that_control_tab_stops")));
        v->addStretch(1);
        return page;
    }

    // ---- Appearance -------------------------------------------------------
    using ColorTree = QList<std::pair<QString, QStringList>>;   // item -> children

    QWidget* buildAppearance() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.theme_colors_fonts")));

        auto* theme = new QComboBox;
        theme->addItems({"Follow operating system", "Light", "Dark"});
        theme->setCurrentIndex(static_cast<int>(draft_.theme));
        connect(theme, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
            draft_.theme = static_cast<ThemeChoice>(i);
            markDirty();
            previewDraftTheme();
        });
        v->addWidget(theme, 0, Qt::AlignLeft);
        auto* preview = check(::openbc::i18n::t("common.preview"), &draft_.previewTheme);
        connect(preview, &QCheckBox::toggled, this, [this](bool) { previewDraftTheme(); });
        v->addWidget(preview);

        auto* tabs = new QTabWidget;
        tabs->addTab(buildColorTab("Folder Views",
                                   {{"Default text", {}}, {"Log panel", {}}, {"Selection", {}},
                                    {"Filtered out", {}},
                                    {"Compare colors", {"Unknown", "Same", "Orphan", "Older", "Newer", "Different"}},
                                    {"Merge colors", {"Left only", "Right only", "Conflict"}}},
                                   true),
                     ::openbc::i18n::t("common.folder_views"));
        tabs->addTab(buildColorTab("File Views",
                                   {{"Default text", {}}, {"Line numbers", {}}, {"Selection", {}},
                                    {"Compare colors", {"Same", "Different", "Left only", "Right only", "Unimportant"}}},
                                   false),
                     ::openbc::i18n::t("common.file_views"));
        tabs->addTab(buildColorTab("Picture Compare",
                                   {{"Background", {}}, {"Compare colors", {"Same pixels", "Different pixels", "Left only", "Right only"}}},
                                   false),
                     ::openbc::i18n::t("common.picture_compare"));
        v->addWidget(tabs, 1);
        v->addWidget(note(::openbc::i18n::t("common.colors_that_no_view_uses_yet")));

        addTextFontControls(v);
        addToolbarControls(v);
        v->addWidget(check(::openbc::i18n::t("common.color_folders_to_reflect_content"), &draft_.colorFoldersToReflectContent));
        v->addWidget(check(::openbc::i18n::t("common.use_gradient_for_center_background"), &draft_.useGradientForCenterBackground));
        v->addWidget(note(::openbc::i18n::t("common.additional_color_schemes_will_be_available")));
        return page;
    }

    // Toolbars of all compare viewers: labels under icons and icon size (style/toolbar_style.h).
    // Smaller screens: turn labels off and pick Small icons.
    void addToolbarControls(QVBoxLayout* v) {
        v->addWidget(heading(::openbc::i18n::t("options.toolbar_heading")));
        v->addWidget(check(::openbc::i18n::t("options.toolbar_show_labels"), &draft_.toolbarShowLabels));
        auto* row = new QHBoxLayout;
        row->addWidget(new QLabel(::openbc::i18n::t("options.toolbar_icon_size")));
        auto* size = new QComboBox;
        size->addItem(::openbc::i18n::t("options.toolbar_icon_small"));
        size->addItem(::openbc::i18n::t("options.toolbar_icon_large"));
        size->setCurrentIndex(draft_.toolbarIconSize == openbc::ui::toolbar::IconSize::Small ? 0 : 1);
        connect(size, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
            draft_.toolbarIconSize = i == 0 ? openbc::ui::toolbar::IconSize::Small
                                            : openbc::ui::toolbar::IconSize::Large;
            markDirty();
        });
        row->addWidget(size);
        row->addStretch(1);
        v->addLayout(row);
        v->addWidget(note(::openbc::i18n::t("options.toolbar_hint")));
    }

    // Font of the Text Compare editors: Beyond Compare's default (else the system fixed-width font),
    // or any font installed on this machine.
    void addTextFontControls(QVBoxLayout* v) {
        v->addWidget(heading(::openbc::i18n::t("common.text_compare_font")));
        auto* useDefault = check(
            ::openbc::i18n::t("common.use_default_font_otherwise_the_system", TextFont::kDefaultFamily),
            &draft_.useSystemFont);
        v->addWidget(useDefault);

        auto* controls = new QWidget;
        auto* grid = new QGridLayout(controls);
        grid->setContentsMargins(20, 0, 0, 0);
        auto* family = new QFontComboBox;   // lists every font installed on the system
        family->setFontFilters(QFontComboBox::AllFonts);
        family->setMinimumWidth(260);
        auto* size = new QSpinBox;
        size->setRange(6, 72);
        size->setSuffix(" pt");
        auto* monospacedOnly = new QCheckBox(::openbc::i18n::t("common.show_monospaced_fonts_only"));
        auto* sample = new QLabel("AaBbYyZz 0123456789 {}[]()<>;:/\\ iIl1 oO0");
        sample->setFrameShape(QFrame::StyledPanel);
        sample->setContentsMargins(6, 4, 6, 4);
        grid->addWidget(new QLabel(::openbc::i18n::t("common.font_2")), 0, 0);
        grid->addWidget(family, 0, 1);
        grid->addWidget(new QLabel(::openbc::i18n::t("common.size")), 0, 2);
        grid->addWidget(size, 0, 3);
        grid->addWidget(monospacedOnly, 1, 1, 1, 3);
        grid->addWidget(sample, 2, 0, 1, 4);
        grid->setColumnStretch(1, 1);

        QFont start = TextFont::defaultFont();
        if (!draft_.customFont.isEmpty()) {
            QFont parsed;
            if (parsed.fromString(draft_.customFont) && !parsed.family().isEmpty()) start = parsed;
        }
        {
            const QSignalBlocker b1(family), b2(size);
            family->setCurrentFont(start);
            size->setValue(start.pointSize() > 0 ? start.pointSize() : TextFont::kDefaultPointSize);
        }
        auto chosen = [family, size]() {
            QFont f = family->currentFont();
            f.setPointSize(size->value());
            return f;
        };
        auto refreshSample = [sample, chosen, useDefault]() {
            sample->setFont(useDefault->isChecked() ? TextFont::defaultFont() : chosen());
        };
        auto store = [this, chosen, refreshSample]() {
            draft_.customFont = chosen().toString();
            refreshSample();
            markDirty();
        };
        connect(family, &QFontComboBox::currentFontChanged, this, [store](const QFont&) { store(); });
        connect(size, qOverload<int>(&QSpinBox::valueChanged), this, [store](int) { store(); });
        connect(monospacedOnly, &QCheckBox::toggled, this, [family, store](bool on) {
            const QFont keep = family->currentFont();
            family->setFontFilters(on ? QFontComboBox::MonospacedFonts : QFontComboBox::AllFonts);
            family->setCurrentFont(keep);
            store();
        });
        controls->setEnabled(!draft_.useSystemFont);
        connect(useDefault, &QCheckBox::toggled, this, [controls, store, refreshSample](bool on) {
            controls->setEnabled(!on);
            if (!on) store();
            else refreshSample();
        });
        refreshSample();
        v->addWidget(controls);
    }

    QWidget* buildColorTab(const QString& tab, const ColorTree& items, bool folderExtras) {
        auto* widget = new QWidget;
        auto* row = new QHBoxLayout(widget);

        auto* tree = new QTreeWidget;
        tree->setHeaderHidden(true);
        tree->setMinimumHeight(190);
        for (const auto& [name, children] : items) {
            auto* top = new QTreeWidgetItem(tree, QStringList{name});
            for (const QString& child : children) new QTreeWidgetItem(top, QStringList{child});
        }
        tree->expandAll();
        row->addWidget(tree, 1);

        auto* side = new QVBoxLayout;
        auto* textColor = new OptionsColorButton;
        auto* background = new OptionsColorButton;
        auto* folderInfo = new OptionsColorButton;
        side->addWidget(new QLabel(::openbc::i18n::t("common.text_color")));
        side->addWidget(textColor);
        side->addWidget(new QLabel(::openbc::i18n::t("common.background")));
        side->addWidget(background);
        if (folderExtras) {
            side->addWidget(new QLabel(::openbc::i18n::t("common.folder_info")));
            side->addWidget(folderInfo);
            side->addWidget(check(::openbc::i18n::t("common.use_stripes"), &draft_.useStripes));
        } else {
            folderInfo->hide();
        }
        side->addStretch(1);
        row->addLayout(side);

        auto currentKey = [tree]() {
            auto* item = tree->currentItem();
            return item ? item->text(0) : QString();
        };
        auto editColors = [this, tab, currentKey](std::function<void(ItemColors&)> change) {
            const QString item = currentKey();
            if (item.isEmpty()) return;
            ItemColors colors = draft_.colors.value(tab + "/" + item);   // overrides only (invalid = theme default)
            change(colors);
            draft_.colors[tab + "/" + item] = colors;
            markDirty();
        };
        textColor->onChanged = [editColors](const QColor& c) { editColors([&](ItemColors& i) { i.text = c; }); };
        background->onChanged = [editColors](const QColor& c) { editColors([&](ItemColors& i) { i.background = c; }); };
        folderInfo->onChanged = [editColors](const QColor& c) { editColors([&](ItemColors& i) { i.folderInfo = c; }); };

        connect(tree, &QTreeWidget::currentItemChanged, this,
                [this, tab, textColor, background, folderInfo](QTreeWidgetItem* item, QTreeWidgetItem*) {
                    const bool leaf = item && item->childCount() == 0;
                    for (auto* b : {textColor, background, folderInfo}) b->setEnabled(leaf);
                    if (!item) return;
                    const ItemColors c = draft_.colorsFor(tab, item->text(0));
                    textColor->setColor(c.text);
                    background->setColor(c.background);
                    folderInfo->setColor(c.folderInfo);
                });
        tree->setCurrentItem(tree->topLevelItem(0));
        return widget;
    }

    // ---- Text Editing -----------------------------------------------------
    QWidget* buildTextEditing() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.text_editing")));
        v->addWidget(check(::openbc::i18n::t("common.auto_indent"), &draft_.autoIndent));
        v->addWidget(check(::openbc::i18n::t("common.backspace_unindents"), &draft_.backspaceUnindents));
        v->addWidget(check(::openbc::i18n::t("common.initialize_text_to_find_to_be"), &draft_.initFindWithCurrentWord));
        v->addWidget(check(::openbc::i18n::t("common.show_filtered_line_counts"), &draft_.showFilteredLineCounts));
        v->addWidget(new QLabel(::openbc::i18n::t("common.number_of_context_lines")));
        v->addWidget(spin(&draft_.contextLines, 0, 99), 0, Qt::AlignLeft);
        v->addSpacing(8);
        v->addWidget(note(::openbc::i18n::t("common.to_set_tab_stops_use_b")));
        v->addStretch(1);
        return page;
    }

    // ---- Text Compare -----------------------------------------------------
    // Which editor implementation NEW text comparisons use (see text_editor_selection.h):
    //   Existing = QPlainTextEdit, Virtual = VirtualTextEditor, Hybrid = chosen per comparison from
    //   the file sizes. Only draft_.textEditor is edited; OK/Apply persists it (preferences.ini).
    // ---- Binary Compare: default view mode, demangling and change filters ----------
    QWidget* buildBinaryCompare() {
        namespace bo = openbc::app::binaryopts;
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("binary.view_mode")));
        v->addWidget(new QLabel(::openbc::i18n::t("options.binary_view_mode_intro")));
        auto* mode = new QComboBox;
        mode->addItem(::openbc::i18n::t("binary.view_summary"));
        mode->addItem(::openbc::i18n::t("binary.view_split"));
        mode->setCurrentIndex(static_cast<int>(draft_.binaryViewMode));
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
            draft_.binaryViewMode = i == 1 ? bo::ViewMode::Split : bo::ViewMode::Summary;
        });
        v->addWidget(mode, 0, Qt::AlignLeft);
        v->addSpacing(8);

        auto* demangle = new QCheckBox(::openbc::i18n::t("binary.demangle"));
        demangle->setChecked(draft_.binaryDemangle);
        connect(demangle, &QCheckBox::toggled, this, [this](bool on) { draft_.binaryDemangle = on; });
        v->addWidget(demangle);
        v->addSpacing(8);

        v->addWidget(heading(::openbc::i18n::t("binary.filters")));
        const std::pair<unsigned, const char*> filters[] = {
            {bo::kHideSymtabStrtab, "binary.filter_symtab"},
            {bo::kHideDebugNotes, "binary.filter_debug"},
            {bo::kHidePadding, "binary.filter_padding"},
            {bo::kHideLocalSymbols, "binary.filter_local"},
        };
        for (const auto& [bit, key] : filters) {
            auto* box = new QCheckBox(::openbc::i18n::t(key));
            box->setChecked((draft_.binaryHideMask & bit) != 0);
            connect(box, &QCheckBox::toggled, this, [this, bit = bit](bool on) {
                draft_.binaryHideMask = on ? (draft_.binaryHideMask | bit) : (draft_.binaryHideMask & ~bit);
            });
            v->addWidget(box);
        }
        v->addWidget(note(::openbc::i18n::t("options.binary_filters_note")));
        v->addStretch(1);
        return page;
    }

    QWidget* buildTextCompare() {
        namespace te = openbc::app::text_editor;
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("options.text_compare")));
        v->addWidget(new QLabel(::openbc::i18n::t("options.editor_used_for_text_comparisons")));
        auto* mode = new QComboBox;
        mode->addItem("Existing Editor");
        mode->addItem("Virtual Editor");
        mode->addItem("Hybrid Mode (Recommended)");
        mode->setCurrentIndex(static_cast<int>(draft_.textEditor.mode));
        v->addWidget(mode, 0, Qt::AlignLeft);
        auto* modeNote = note("");
        v->addWidget(modeNote);
        v->addSpacing(8);

        auto* thresholdBox = new QWidget;
        auto* tv = new QVBoxLayout(thresholdBox);
        tv->setContentsMargins(0, 0, 0, 0);
        tv->addWidget(new QLabel(::openbc::i18n::t("options.large_file_threshold_used_by_hybrid")));
        auto* row = new QHBoxLayout;
        auto* value = new QSpinBox;
        auto* unit = new QComboBox;
        for (const te::Unit u : {te::Unit::KB, te::Unit::MB, te::Unit::GB}) unit->addItem(te::unitName(u));
        unit->setCurrentIndex(static_cast<int>(draft_.textEditor.thresholdUnit));
        // Largest value per unit so the byte count can never exceed te::kMaxThresholdBytes (64 GB):
        // validation by construction, plus the overflow-safe check in text_editor_selection.h.
        auto limitFor = [](int unitIndex) {
            return static_cast<int>(te::kMaxThresholdBytes / te::unitBytes(static_cast<te::Unit>(unitIndex)));
        };
        value->setRange(1, limitFor(unit->currentIndex()));
        value->setValue(static_cast<int>(qMin<std::uint64_t>(draft_.textEditor.thresholdValue, value->maximum())));
        row->addWidget(value);
        row->addWidget(unit);
        row->addStretch(1);
        tv->addLayout(row);
        auto* validation = note("");
        tv->addWidget(validation);
        v->addWidget(thresholdBox);
        v->addWidget(note(::openbc::i18n::t("options.in_hybrid_mode_a_comparison_uses")));
        v->addSpacing(6);
        v->addWidget(note(::openbc::i18n::t("options.changes_apply_to_comparisons_opened_afterwards")));
        v->addStretch(1);

        auto refresh = [this, mode, modeNote, thresholdBox, value, unit, validation]() {
            namespace te = openbc::app::text_editor;
            static const char* const kModeText[] = {
                "Always use the current QPlainTextEdit editor (editable, all features).",
                "Always use the virtual editor: memory-mapped, renders only visible rows, practical for very large "
                "files. Read-only.",
                "Choose automatically per comparison from the file sizes and the threshold below."};
            modeNote->setText(kModeText[qBound(0, mode->currentIndex(), 2)]);
            thresholdBox->setEnabled(mode->currentIndex() == static_cast<int>(te::Mode::Hybrid));
            std::string error;
            te::Settings s = draft_.textEditor;
            const bool ok = te::isValid(s, &error);
            validation->setText(ok ? QString() : QString::fromStdString(error));
            Q_UNUSED(value) Q_UNUSED(unit)
        };
        connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, refresh](int i) {
            draft_.textEditor.mode = static_cast<openbc::app::text_editor::Mode>(i);
            markDirty();
            refresh();
        });
        connect(unit, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, value, limitFor, refresh](int i) {
                    value->setMaximum(limitFor(i));          // clamps the value into the new unit's range
                    draft_.textEditor.thresholdUnit = static_cast<openbc::app::text_editor::Unit>(i);
                    draft_.textEditor.thresholdValue = static_cast<std::uint64_t>(value->value());
                    markDirty();
                    refresh();
                });
        connect(value, qOverload<int>(&QSpinBox::valueChanged), this, [this, refresh](int n) {
            draft_.textEditor.thresholdValue = static_cast<std::uint64_t>(qMax(0, n));
            markDirty();
            refresh();
        });
        refresh();
        return page;
    }

    // ---- Syntax Highlighting ----------------------------------------------
    // One table with the effective rule per extension / file name (built-in or the user's own),
    // and an editor row to add or change a rule. Only draft_.syntaxMappings is edited; OK/Apply
    // saves it to the profile and open comparisons re-highlight (see syntax_mappings.h).
    QWidget* buildSyntaxHighlighting() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.syntax_highlighting")));
        const SyntaxCatalog& catalog = SyntaxCatalog::get();
        v->addWidget(note(::openbc::i18n::t("common.choose_the_highlighting_language_for_a")));

        auto* filterRow = new QHBoxLayout;
        auto* filter = new QLineEdit;
        filter->setPlaceholderText(::openbc::i18n::t("common.filter_by_extension_file_name_or"));
        filter->setClearButtonEnabled(true);
        auto* mineOnly = new QCheckBox(::openbc::i18n::t("common.show_only_my_mappings"));
        filterRow->addWidget(filter, 1);
        filterRow->addWidget(mineOnly);
        v->addLayout(filterRow);

        auto* table = new QTableWidget(0, 4);
        table->setObjectName("syntaxMappingsTable");
        table->setHorizontalHeaderLabels({"Extension / file name", "Language", "Source", "Highlighting"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setStretchLastSection(true);
        table->setColumnWidth(0, 180);
        table->setColumnWidth(1, 170);
        table->setColumnWidth(2, 190);
        table->setMinimumHeight(260);
        v->addWidget(table, 1);

        auto* summary = new QLabel(::openbc::i18n::t("common.built_in_languages_built_in_extensions", catalog.languages().size(), catalog.entries().size()));
        v->addWidget(summary);

        v->addWidget(rule());
        auto* form = new QGridLayout;
        auto* key = new QLineEdit;
        key->setObjectName("syntaxMappingKey");
        key->setPlaceholderText(::openbc::i18n::t("common.cpp_h_makefile"));
        auto* language = new QComboBox;
        language->setObjectName("syntaxMappingLanguage");
        language->setEditable(true);
        language->setInsertPolicy(QComboBox::NoInsert);
        language->setMinimumWidth(220);
        QStringList names;
        for (const SyntaxLanguage& entry : catalog.languages()) names << entry.name;
        names.sort(Qt::CaseInsensitive);
        language->addItems(names);
        if (auto* completer = language->completer()) {
            completer->setCompletionMode(QCompleter::PopupCompletion);
            completer->setFilterMode(Qt::MatchContains);
            completer->setCaseSensitivity(Qt::CaseInsensitive);
        }
        language->setCurrentIndex(-1);
        language->lineEdit()->setPlaceholderText(::openbc::i18n::t("common.language_type_to_search"));
        auto* addButton = new QPushButton(::openbc::i18n::t("common.add_update"));
        addButton->setObjectName("syntaxMappingAdd");
        auto* removeButton = new QPushButton(::openbc::i18n::t("common.remove"));
        removeButton->setObjectName("syntaxMappingRemove");
        removeButton->setEnabled(false);
        removeButton->setToolTip(::openbc::i18n::t("common.removes_your_mapping_for_the_selected"));
        form->addWidget(new QLabel(::openbc::i18n::t("common.extension_or_file_name")), 0, 0);
        form->addWidget(new QLabel(::openbc::i18n::t("common.language")), 0, 1);
        form->addWidget(key, 1, 0);
        form->addWidget(language, 1, 1);
        form->addWidget(addButton, 1, 2);
        form->addWidget(removeButton, 1, 3);
        form->setColumnStretch(0, 1);
        form->setColumnStretch(1, 1);
        v->addLayout(form);
        auto* status = new QLabel;
        status->setObjectName("syntaxMappingStatus");
        status->setWordWrap(true);
        v->addWidget(status);

        // Rebuilds the table from the built-in catalog plus draft_.syntaxMappings.
        auto populate = [=]() {
            const QString needle = filter->text().trimmed().toLower();
            QHash<QString, QString> custom;
            for (const SyntaxMapping& m : draft_.syntaxMappings) custom.insert(m.key, m.language);
            struct Row { QString key, language, source; };
            QList<Row> rows;
            QSet<QString> seen;
            for (const SyntaxCatalogEntry& e : catalog.entries()) {
                if (seen.contains(e.key)) continue;
                seen.insert(e.key);
                const auto it = custom.constFind(e.key);
                if (it != custom.constEnd())
                    rows.append({e.key, it.value(), "Custom (overrides " + e.language + ")"});
                else
                    rows.append({e.key, e.language, e.fileName ? "Built-in (file name)" : "Built-in"});
            }
            for (const SyntaxMapping& m : draft_.syntaxMappings)
                if (!seen.contains(m.key)) rows.append({m.key, m.language, "Custom"});
            std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
                return a.key.compare(b.key, Qt::CaseInsensitive) < 0;
            });

            QSignalBlocker block(table);
            table->setRowCount(0);
            for (const Row& r : rows) {
                const bool isCustom = r.source.startsWith("Custom");
                if (mineOnly->isChecked() && !isCustom) continue;
                if (!needle.isEmpty() && !r.key.toLower().contains(needle) &&
                    !r.language.toLower().contains(needle) && !r.source.toLower().contains(needle))
                    continue;
                const SyntaxLanguage* info = catalog.findLanguage(r.language);
                QString quality = "Exact";
                if (info && info->engine == "plain") quality = "None (plain text)";
                else if (info && info->approximate) quality = "Approximate";
                const int row = table->rowCount();
                table->insertRow(row);
                const QStringList cells{r.key, r.language, r.source, quality};
                for (int c = 0; c < cells.size(); ++c) {
                    auto* item = new QTableWidgetItem(cells[c]);
                    if (isCustom) {
                        QFont f = item->font();
                        f.setBold(true);
                        item->setFont(f);
                    }
                    table->setItem(row, c, item);
                }
            }
            removeButton->setEnabled(false);
        };

        // Selecting a row loads it into the editor row.
        auto syncEditor = [=]() {
            if (table->selectedItems().isEmpty()) {
                removeButton->setEnabled(false);
                return;
            }
            const int row = table->currentRow();
            key->setText(table->item(row, 0)->text());
            language->setCurrentText(table->item(row, 1)->text());
            removeButton->setEnabled(table->item(row, 2)->text().startsWith("Custom"));
        };
        auto selectKey = [=](const QString& wanted) {
            for (int row = 0; row < table->rowCount(); ++row) {
                if (table->item(row, 0)->text() != wanted) continue;
                table->selectRow(row);
                table->scrollToItem(table->item(row, 0));
                syncEditor();
                return;
            }
        };

        connect(filter, &QLineEdit::textChanged, this, [populate](const QString&) { populate(); });
        connect(mineOnly, &QCheckBox::toggled, this, [populate](bool) { populate(); });
        connect(table, &QTableWidget::itemSelectionChanged, this, [=]() {
            syncEditor();
            status->clear();
        });

        connect(addButton, &QPushButton::clicked, this, [=]() {
            const QString k = SyntaxCatalog::normalizeKey(key->text());
            if (k.isEmpty()) {
                status->setText(::openbc::i18n::t("common.enter_an_extension_such_as_cpp"));
                return;
            }
            const SyntaxLanguage* chosen = catalog.findLanguage(language->currentText());
            if (!chosen) {
                status->setText(::openbc::i18n::t("common.is_not_a_known_language_pick", language->currentText().trimmed()));
                return;
            }
            auto& list = draft_.syntaxMappings;
            int existing = -1;
            for (int i = 0; i < list.size(); ++i)
                if (list[i].key == k) existing = i;
            QString message;
            if (catalog.builtInLanguageFor(k) == chosen->name) {
                // Same as the built-in rule: nothing to store, and a leftover override goes away.
                if (existing >= 0) {
                    list.removeAt(existing);
                    markDirty();
                }
                message = QString("%1 uses %2 by default.").arg(k, chosen->name);
            } else {
                if (existing >= 0) list[existing].language = chosen->name;
                else list.append({k, chosen->name});
                markDirty();
                message = QString("%1 will use %2.").arg(k, chosen->name);
            }
            populate();
            selectKey(k);
            status->setText(message);  // after selectKey: selecting a row clears the status
        });

        connect(removeButton, &QPushButton::clicked, this, [=]() {
            if (table->selectedItems().isEmpty()) return;
            const QString k = table->item(table->currentRow(), 0)->text();
            auto& list = draft_.syntaxMappings;
            for (int i = 0; i < list.size(); ++i) {
                if (list[i].key != k) continue;
                list.removeAt(i);
                markDirty();
                break;
            }
            const QString fallback = catalog.builtInLanguageFor(k);
            populate();
            selectKey(k);
            status->setText(fallback.isEmpty() ? ::openbc::i18n::t("common.removed_the_mapping_for", k)
                                               : ::openbc::i18n::t("common.removed_uses_again", k, fallback));
        });

        populate();
        return page;
    }

    // ---- Next Difference --------------------------------------------------
    QWidget* buildNextDifference() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.next_difference")));
        v->addWidget(check(::openbc::i18n::t("common.when_loading_new_files_go_to"), &draft_.goToFirstDifferenceOnLoad));
        v->addWidget(check(::openbc::i18n::t("common.go_to_next_difference_in_files"),
                           &draft_.goToNextDifferenceAfterCopy));
        v->addWidget(check(::openbc::i18n::t("common.limit_next_difference_files_to_current"),
                           &draft_.limitNextDifferenceFilesToFolder));
        v->addWidget(new QLabel(::openbc::i18n::t("common.when_no_more_differences")));
        v->addWidget(check(::openbc::i18n::t("common.wrap_around_to_first_difference"), &draft_.wrapAroundToFirstDifference));
        v->addWidget(check(::openbc::i18n::t("common.show_message_panel"), &draft_.showMessagePanel));
        v->addStretch(1);
        return page;
    }

    // ---- Backups ----------------------------------------------------------
    QWidget* buildBackups() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.backups")));
        auto* beforeCopy = check(::openbc::i18n::t("common.back_up_files_before_copy"), &draft_.backupBeforeCopy);
        auto* beforeSave = check(::openbc::i18n::t("common.back_up_files_before_save"), &draft_.backupBeforeSave);
        v->addWidget(beforeCopy);
        v->addWidget(beforeSave);

        auto* naming = new QWidget;
        auto* grid = new QGridLayout(naming);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->addWidget(new QLabel(::openbc::i18n::t("common.back_up_abc_txt_as")), 0, 0, 1, 3);
        auto* group = new QButtonGroup(this);
        struct Scheme { const char* label; BackupNaming value; };
        const Scheme schemes[] = {
            {"abc.~txt", BackupNaming::TildeInExtension}, {"abc.txt~", BackupNaming::TildeAfterName},
            {"abc.txt.bak", BackupNaming::AppendBak},     {"~abc.txt", BackupNaming::TildePrefix},
            {"abc.bak", BackupNaming::ReplaceWithBak},    {"abc.bak.txt", BackupNaming::BakBeforeExt},
        };
        for (int i = 0; i < 6; ++i)
            grid->addWidget(radio(schemes[i].label, &draft_.backupNaming, schemes[i].value, group),
                            1 + i / 3, i % 3);
        auto* inFolder = radio(::openbc::i18n::t("common.abc_txt_in_this_folder"), &draft_.backupNaming, BackupNaming::InFolder, group);
        grid->addWidget(inFolder, 3, 0, 1, 3);
        auto* folder = new QLineEdit(draft_.backupFolder);
        auto* browse = new QPushButton("...");
        browse->setFixedWidth(32);
        grid->addWidget(folder, 4, 0, 1, 2);
        grid->addWidget(browse, 4, 2, 1, 1, Qt::AlignLeft);
        connect(folder, &QLineEdit::textChanged, this, [this](const QString& t) {
            draft_.backupFolder = t;
            markDirty();
        });
        connect(browse, &QPushButton::clicked, this, [this, folder]() {
            const QString dir = QFileDialog::getExistingDirectory(this, ::openbc::i18n::t("common.backup_folder"), folder->text());
            if (!dir.isEmpty()) folder->setText(dir);
        });
        v->addWidget(naming);

        auto refresh = [=]() {
            const bool on = beforeCopy->isChecked() || beforeSave->isChecked();
            naming->setEnabled(on);
            folder->setEnabled(on && inFolder->isChecked());
            browse->setEnabled(on && inFolder->isChecked());
        };
        connect(beforeCopy, &QCheckBox::toggled, this, refresh);
        connect(beforeSave, &QCheckBox::toggled, this, refresh);
        connect(inFolder, &QRadioButton::toggled, this, refresh);
        refresh();
        v->addStretch(1);
        return page;
    }

    // ---- File Operations --------------------------------------------------
    QWidget* buildFileOperations() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.confirmations")));
        v->addWidget(check(::openbc::i18n::t("common.confirm_file_copy"), &draft_.confirmCopy));
        v->addWidget(check(::openbc::i18n::t("common.confirm_file_move"), &draft_.confirmMove));
        v->addWidget(check(::openbc::i18n::t("common.confirm_replacing_deleting_read_only_files"), &draft_.confirmReplaceReadOnly));
        v->addWidget(check(::openbc::i18n::t("common.confirm_replacing_deleting_system_files"), &draft_.confirmReplaceSystem));
        v->addWidget(check(::openbc::i18n::t("common.confirm_overwriting_newer_files"), &draft_.confirmOverwriteNewer));
        v->addWidget(check(::openbc::i18n::t("common.confirm_replacing_files_during_move"), &draft_.confirmReplaceDuringMove));
        v->addWidget(check(::openbc::i18n::t("common.confirm_content_compare"), &draft_.confirmContentCompare));
        auto* del = check(::openbc::i18n::t("common.confirm_file_delete"), &draft_.confirmDelete);
        v->addWidget(del);
        auto* explicitSide = check(::openbc::i18n::t("common.require_explicit_side_selection_in_delete"),
                                   &draft_.requireExplicitSideInDelete);
        explicitSide->setEnabled(draft_.confirmDelete);
        connect(del, &QCheckBox::toggled, explicitSide, &QWidget::setEnabled);
        v->addLayout(indented(explicitSide));
        v->addWidget(check(::openbc::i18n::t("common.confirm_file_merge"), &draft_.confirmMerge));

        v->addWidget(new QLabel(::openbc::i18n::t("common.synchronize_confirmations")));
        auto* group = new QButtonGroup(this);
        v->addWidget(radio(::openbc::i18n::t("common.prompt"), &draft_.syncConfirmation, SyncConfirmation::Prompt, group));
        v->addWidget(radio(::openbc::i18n::t("common.yes_to_all"), &draft_.syncConfirmation, SyncConfirmation::YesToAll, group));
        v->addWidget(radio(::openbc::i18n::t("common.no_to_all"), &draft_.syncConfirmation, SyncConfirmation::NoToAll, group));

        v->addWidget(rule());
        v->addWidget(heading(::openbc::i18n::t("common.filtered_items")));
        v->addWidget(note(::openbc::i18n::t("common.actions_performed_on_folders_that_contain")));
        v->addWidget(check(::openbc::i18n::t("common.include_hidden_items_by_default"), &draft_.includeHiddenItemsByDefault));
        v->addStretch(1);
        return page;
    }

    // ---- Archive Types ---------------------------------------------------
    QWidget* buildArchiveTypes() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("options.java_decompiler")));
        auto* enabled = check(::openbc::i18n::t("options.enable_java_class_and_jar_decompilation"),
                              &draft_.javaDecompilerEnabled);
        v->addWidget(enabled);

        auto* jarPath = new QLineEdit(draft_.decompilerJarPath);
        jarPath->setPlaceholderText(::openbc::i18n::t("options.bundled_cfr_or_cfr_executable_on"));
        auto* browseJar = new QPushButton(::openbc::i18n::t("options.browse"));
        auto* decompilerRow = new QHBoxLayout;
        decompilerRow->addWidget(jarPath, 1);
        decompilerRow->addWidget(browseJar);
        v->addWidget(new QLabel(::openbc::i18n::t("options.decompiler_executable_or_jar")));
        v->addLayout(decompilerRow);

        auto* javaPath = new QLineEdit(draft_.javaBinPath);
        javaPath->setPlaceholderText(::openbc::i18n::t("options.java_from_path"));
        auto* browseJava = new QPushButton(::openbc::i18n::t("options.browse"));
        auto* javaRow = new QHBoxLayout;
        javaRow->addWidget(javaPath, 1);
        javaRow->addWidget(browseJava);
        v->addWidget(new QLabel(::openbc::i18n::t("options.java_runtime_executable")));
        v->addLayout(javaRow);

        auto* test = new QPushButton(::openbc::i18n::t("options.test_decompiler"));
        auto* testResult = new QLabel;
        testResult->setWordWrap(true);
        auto* testRow = new QHBoxLayout;
        testRow->addWidget(test);
        testRow->addWidget(testResult, 1);
        v->addLayout(testRow);

        const auto updateDraft = [this](const QString& path, QString AppOptions::*field) {
            draft_.*field = path;
            markDirty();
        };
        connect(jarPath, &QLineEdit::textChanged, this,
                [updateDraft](const QString& path) {
                    updateDraft(path, &AppOptions::decompilerJarPath);
                });
        connect(javaPath, &QLineEdit::textChanged, this,
                [updateDraft](const QString& path) {
                    updateDraft(path, &AppOptions::javaBinPath);
                });
        connect(browseJar, &QPushButton::clicked, this, [this, jarPath]() {
            const QString path = QFileDialog::getOpenFileName(
                this, ::openbc::i18n::t("options.select_java_decompiler"), jarPath->text(),
                "JAR files (*.jar);;Executables and all files (*)");
            if (!path.isEmpty()) jarPath->setText(path);
        });
        connect(browseJava, &QPushButton::clicked, this, [this, javaPath]() {
#ifdef Q_OS_WIN
            const QString filter = "Java executable (java.exe);;Executables and all files (*)";
#else
            const QString filter = "Executables and all files (*)";
#endif
            const QString path = QFileDialog::getOpenFileName(
                this, ::openbc::i18n::t("options.select_java_runtime"), javaPath->text(), filter);
            if (!path.isEmpty()) javaPath->setText(path);
        });
        connect(test, &QPushButton::clicked, this,
                [jarPath, javaPath, testResult]() {
                    JavaDecompilerConfiguration configuration;
                    configuration.decompilerPath = jarPath->text().trimmed();
                    configuration.javaBinPath = javaPath->text().trimmed();
                    QString error;
                    if (JavaDecompilerAdapter::testConfiguration(configuration, &error)) {
                        testResult->setText(::openbc::i18n::t("options.decompiler_is_available_and_responded_successful"));
                        testResult->setStyleSheet("color: palette(text);");
                    } else {
                        testResult->setText(error);
                        testResult->setStyleSheet(::openbc::ui::theme::textStyle(::openbc::ui::theme::Token::error));
                    }
                });
        connect(enabled, &QCheckBox::toggled, this, [this](bool checked) {
            draft_.javaDecompilerEnabled = checked;
            markDirty();
        });

        const auto updateEnabledControls = [enabled, jarPath, browseJar, javaPath, browseJava]() {
            const bool active = enabled->isChecked();
            jarPath->setEnabled(active);
            browseJar->setEnabled(active);
            javaPath->setEnabled(active);
            browseJava->setEnabled(active);
        };
        connect(enabled, &QCheckBox::toggled, this, updateEnabledControls);
        updateEnabledControls();
        v->addStretch(1);
        return page;
    }

    // ---- Folder Compare: file matching -------------------------------------
    // Per-file-type choice between size/timestamp and a content hash (and which hash). The rules
    // are evaluated by the backend (openbc-core hash_policy.rs); this page edits one text line.
    QWidget* buildFolderCompare() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("options.fc_heading")));
        v->addWidget(note(::openbc::i18n::t("options.fc_note")));

        auto* enabled = check(::openbc::i18n::t("options.fc_enable"), &draft_.matchByFileType);
        v->addWidget(enabled);

        // Working copy of the rules; every edit re-serializes it into the draft.
        auto cfg = std::make_shared<matchpolicy::Config>(matchpolicy::effective(draft_.matchPolicyConfig));

        auto* fallbackRow = new QHBoxLayout;
        fallbackRow->addWidget(new QLabel(::openbc::i18n::t("options.fc_fallback")));
        auto* fallback = new QComboBox;
        for (const QString& id : matchpolicy::methodIds()) fallback->addItem(matchpolicy::methodLabel(id), id);
        fallback->setCurrentIndex(std::max(0, fallback->findData(cfg->fallback)));
        fallbackRow->addWidget(fallback);
        fallbackRow->addStretch(1);
        v->addLayout(fallbackRow);

        auto* table = new QTableWidget(0, 3);
        table->setHorizontalHeaderLabels({::openbc::i18n::t("options.fc_col_type"),
                                          ::openbc::i18n::t("options.fc_col_ext"),
                                          ::openbc::i18n::t("options.fc_col_method")});
        table->horizontalHeader()->setStretchLastSection(false);
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
        table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table->setColumnWidth(0, 130);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->verticalHeader()->setVisible(false);
        v->addWidget(table, 1);

        auto* checkRow = new QHBoxLayout;
        auto* ignoreTimestamp = check(::openbc::i18n::t("options.fc_ignore_timestamp"), &draft_.ignoreModifyTimestamp);
        auto* byteForByte = check(::openbc::i18n::t("options.fc_byte_for_byte"), &draft_.byteForByte);
        checkRow->addWidget(ignoreTimestamp);
        checkRow->addWidget(byteForByte);
        v->addLayout(checkRow);

        auto loading = std::make_shared<bool>(false);
        const auto pushToDraft = [this, cfg, table, fallback, loading]() {
            if (*loading) return;
            cfg->fallback = fallback->currentData().toString();
            cfg->rules.clear();
            for (int row = 0; row < table->rowCount(); ++row) {
                matchpolicy::Rule rule;
                rule.name = table->item(row, 0) ? table->item(row, 0)->text().trimmed() : QString();
                rule.extensions = matchpolicy::normalizeExtensions(
                    (table->item(row, 1) ? table->item(row, 1)->text() : QString()).split(','));
                if (auto* combo = qobject_cast<QComboBox*>(table->cellWidget(row, 2)))
                    rule.method = combo->currentData().toString();
                if (rule.name.isEmpty()) rule.name = QStringLiteral("custom");
                cfg->rules.push_back(rule);
            }
            draft_.matchPolicyConfig = matchpolicy::serialize(*cfg);
            markDirty();
        };

        const auto addRow = [table, pushToDraft](const matchpolicy::Rule& rule) {
            const int row = table->rowCount();
            table->insertRow(row);
            table->setItem(row, 0, new QTableWidgetItem(rule.name));
            table->setItem(row, 1, new QTableWidgetItem(rule.extensions.join(", ")));
            auto* combo = new QComboBox;
            for (const QString& id : matchpolicy::methodIds()) combo->addItem(matchpolicy::methodLabel(id), id);
            combo->setCurrentIndex(std::max(0, combo->findData(rule.method)));
            table->setCellWidget(row, 2, combo);
            QObject::connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), table,
                             [pushToDraft](int) { pushToDraft(); });
        };

        const auto fill = [table, cfg, fallback, addRow, loading]() {
            *loading = true;
            table->setRowCount(0);
            fallback->setCurrentIndex(std::max(0, fallback->findData(cfg->fallback)));
            for (const matchpolicy::Rule& rule : cfg->rules) addRow(rule);
            *loading = false;
        };
        fill();

        auto* buttons = new QHBoxLayout;
        auto* add = new QPushButton(::openbc::i18n::t("options.fc_add"));
        auto* remove = new QPushButton(::openbc::i18n::t("options.fc_remove"));
        auto* reset = new QPushButton(::openbc::i18n::t("options.fc_reset"));
        buttons->addWidget(add);
        buttons->addWidget(remove);
        buttons->addStretch(1);
        buttons->addWidget(reset);
        v->addLayout(buttons);
        v->addWidget(note(::openbc::i18n::t("options.fc_hint")));

        connect(table, &QTableWidget::itemChanged, this, [pushToDraft](QTableWidgetItem*) { pushToDraft(); });
        connect(fallback, qOverload<int>(&QComboBox::currentIndexChanged), this, [pushToDraft](int) { pushToDraft(); });
        connect(add, &QPushButton::clicked, this, [table, addRow, pushToDraft]() {
            addRow({QStringLiteral("custom"), {}, QStringLiteral("md5")});
            table->setCurrentCell(table->rowCount() - 1, 1);
            table->editItem(table->item(table->rowCount() - 1, 1));
            pushToDraft();
        });
        connect(remove, &QPushButton::clicked, this, [table, pushToDraft]() {
            const int row = table->currentRow();
            if (row >= 0) {
                table->removeRow(row);
                pushToDraft();
            }
        });
        connect(reset, &QPushButton::clicked, this, [this, cfg, fill]() {
            *cfg = matchpolicy::parse(matchpolicy::builtinLine());
            fill();
            draft_.matchPolicyConfig.clear();  // empty = built-in defaults
            markDirty();
        });
        // The table is only meaningful while per-file-type matching is on.
        const auto syncEnabled = [table, fallback, add, remove, reset](bool on) {
            for (QWidget* w : std::initializer_list<QWidget*>{table, fallback, add, remove, reset}) w->setEnabled(on);
        };
        syncEnabled(draft_.matchByFileType);
        connect(enabled, &QCheckBox::toggled, this, syncEnabled);
        return page;
    }

    QWidget* buildFolderFilters() {
        auto* page = new QWidget;
        auto* root = new QVBoxLayout(page);
        auto* tabs = new QTabWidget(page);
        auto* nameFilters = new QWidget(tabs);
        auto* nameLayout = new QVBoxLayout(nameFilters);
        nameLayout->addWidget(heading(::openbc::i18n::t("common.name_filters")));
        nameLayout->addWidget(new QLabel(
            ::openbc::i18n::t("options.choose_the_filter_preset_applied_to")));
        auto* defaultPreset = new QComboBox(nameFilters);
        defaultPreset->addItem("Built-in default", QString());
        for (const FolderFilterPreset& preset : draft_.folderFilterPresets)
            defaultPreset->addItem(preset.name, preset.name);
        const int defaultIndex =
            defaultPreset->findData(draft_.defaultFolderFilterPreset);
        defaultPreset->setCurrentIndex(defaultIndex < 0 ? 0 : defaultIndex);
        nameLayout->addWidget(new QLabel(::openbc::i18n::t("options.default_preset_for_folders")));
        nameLayout->addWidget(defaultPreset, 0, Qt::AlignLeft);
        nameLayout->addStretch(1);
        tabs->addTab(nameFilters, ::openbc::i18n::t("common.name_filters"));

        auto* misc = new QWidget(tabs);
        auto* miscLayout = new QVBoxLayout(misc);
        miscLayout->addWidget(heading(::openbc::i18n::t("options.name_filter_presets")));
        auto* table = new QTableWidget(0, 5, misc);
        table->setHorizontalHeaderLabels(
            {"Name", "Include files", "Exclude files", "Include folders",
             "Exclude folders"});
        table->verticalHeader()->hide();
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->horizontalHeader()->setStretchLastSection(true);
        table->horizontalHeader()->setSectionResizeMode(
            0, QHeaderView::ResizeToContents);
        miscLayout->addWidget(table, 1);

        auto* name = new QLineEdit(misc);
        auto* includeFiles = new QLineEdit(misc);
        auto* excludeFiles = new QLineEdit(misc);
        auto* includeFolders = new QLineEdit(misc);
        auto* excludeFolders = new QLineEdit(misc);
        auto* fields = new QGridLayout;
        fields->addWidget(new QLabel(::openbc::i18n::t("common.name")), 0, 0);
        fields->addWidget(name, 0, 1);
        fields->addWidget(new QLabel(::openbc::i18n::t("options.include_files")), 1, 0);
        fields->addWidget(includeFiles, 1, 1);
        fields->addWidget(new QLabel(::openbc::i18n::t("options.exclude_files")), 2, 0);
        fields->addWidget(excludeFiles, 2, 1);
        fields->addWidget(new QLabel(::openbc::i18n::t("options.include_folders")), 3, 0);
        fields->addWidget(includeFolders, 3, 1);
        fields->addWidget(new QLabel(::openbc::i18n::t("options.exclude_folders")), 4, 0);
        fields->addWidget(excludeFolders, 4, 1);
        miscLayout->addLayout(fields);
        auto* add = new QPushButton(::openbc::i18n::t("options.add"));
        auto* update = new QPushButton(::openbc::i18n::t("options.update"));
        auto* remove = new QPushButton(::openbc::i18n::t("common.delete"));
        auto* defaults = new QPushButton(::openbc::i18n::t("options.defaults"));
        auto* buttons = new QHBoxLayout;
        buttons->addWidget(add);
        buttons->addWidget(update);
        buttons->addWidget(remove);
        buttons->addStretch(1);
        buttons->addWidget(defaults);
        miscLayout->addLayout(buttons);
        tabs->addTab(misc, ::openbc::i18n::t("options.misc"));
        root->addWidget(tabs);

        const auto refreshTable = [this, table]() {
            table->setRowCount(0);
            for (const FolderFilterPreset& preset : draft_.folderFilterPresets) {
                const int row = table->rowCount();
                table->insertRow(row);
                const QStringList values{preset.name, preset.includeFiles,
                                         preset.excludeFiles, preset.includeFolders,
                                         preset.excludeFolders};
                for (int column = 0; column < values.size(); ++column)
                    table->setItem(row, column, new QTableWidgetItem(values[column]));
            }
        };
        const auto refreshDefaultPresets = [this, defaultPreset]() {
            const QString selected = draft_.defaultFolderFilterPreset;
            const QSignalBlocker blocker(defaultPreset);
            defaultPreset->clear();
            defaultPreset->addItem("Built-in default", QString());
            for (const FolderFilterPreset& preset : draft_.folderFilterPresets)
                defaultPreset->addItem(preset.name, preset.name);
            const int index = defaultPreset->findData(selected);
            defaultPreset->setCurrentIndex(index < 0 ? 0 : index);
        };
        const auto clearEditor = [name, includeFiles, excludeFiles, includeFolders,
                                  excludeFolders]() {
            name->clear();
            includeFiles->setText("*.*");
            excludeFiles->clear();
            includeFolders->setText("*");
            excludeFolders->clear();
        };
        refreshTable();
        clearEditor();

        connect(defaultPreset, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, defaultPreset](int) {
                    draft_.defaultFolderFilterPreset =
                        defaultPreset->currentData().toString();
                    markDirty();
                });
        connect(table, &QTableWidget::itemSelectionChanged, this,
                [table, name, includeFiles, excludeFiles, includeFolders,
                 excludeFolders]() {
                    const int row = table->currentRow();
                    if (row < 0)
                        return;
                    name->setText(table->item(row, 0)->text());
                    includeFiles->setText(table->item(row, 1)->text());
                    excludeFiles->setText(table->item(row, 2)->text());
                    includeFolders->setText(table->item(row, 3)->text());
                    excludeFolders->setText(table->item(row, 4)->text());
                });
        connect(add, &QPushButton::clicked, this,
                [this, name, includeFiles, excludeFiles, includeFolders,
                 excludeFolders, table, refreshTable,
                 refreshDefaultPresets]() {
                    const QString presetName = name->text().trimmed();
                    if (presetName.isEmpty()) {
                        QMessageBox::warning(this, ::openbc::i18n::t("common.folder_filters"),
                                             ::openbc::i18n::t("common.enter_a_preset_name"));
                        return;
                    }
                    for (const FolderFilterPreset& preset :
                         draft_.folderFilterPresets) {
                        if (preset.name.compare(presetName, Qt::CaseInsensitive) == 0) {
                            QMessageBox::warning(this, ::openbc::i18n::t("common.folder_filters"),
                                                 ::openbc::i18n::t("common.a_preset_with_that_name_already"));
                            return;
                        }
                    }
                    draft_.folderFilterPresets.append(
                        {presetName, includeFiles->text(), excludeFiles->text(),
                         includeFolders->text(), excludeFolders->text()});
                    refreshTable();
                    refreshDefaultPresets();
                    table->selectRow(table->rowCount() - 1);
                    markDirty();
                });
        connect(update, &QPushButton::clicked, this,
                [this, name, includeFiles, excludeFiles, includeFolders,
                 excludeFolders, table, refreshTable,
                 refreshDefaultPresets]() {
                    const int row = table->currentRow();
                    const QString presetName = name->text().trimmed();
                    if (row < 0 || presetName.isEmpty())
                        return;
                    for (int i = 0; i < draft_.folderFilterPresets.size(); ++i) {
                        if (i != row &&
                            draft_.folderFilterPresets[i].name.compare(
                                presetName, Qt::CaseInsensitive) == 0) {
                            QMessageBox::warning(this, ::openbc::i18n::t("common.folder_filters"),
                                                 ::openbc::i18n::t("common.a_preset_with_that_name_already"));
                            return;
                        }
                    }
                    const QString previousName =
                        draft_.folderFilterPresets[row].name;
                    draft_.folderFilterPresets[row] =
                        {presetName, includeFiles->text(), excludeFiles->text(),
                         includeFolders->text(), excludeFolders->text()};
                    if (draft_.defaultFolderFilterPreset == previousName)
                        draft_.defaultFolderFilterPreset = presetName;
                    refreshTable();
                    refreshDefaultPresets();
                    table->selectRow(row);
                    markDirty();
                });
        connect(remove, &QPushButton::clicked, this,
                [this, table, refreshTable, refreshDefaultPresets,
                 clearEditor]() {
                    const int row = table->currentRow();
                    if (row < 0)
                        return;
                    const QString removed = draft_.folderFilterPresets[row].name;
                    draft_.folderFilterPresets.removeAt(row);
                    if (draft_.defaultFolderFilterPreset == removed)
                        draft_.defaultFolderFilterPreset.clear();
                    refreshDefaultPresets();
                    refreshTable();
                    clearEditor();
                    markDirty();
                });
        connect(defaults, &QPushButton::clicked, this,
                [this, defaultPreset, refreshTable, refreshDefaultPresets,
                 clearEditor]() {
                    draft_.folderFilterPresets = defaultFolderFilterPresets();
                    draft_.defaultFolderFilterPreset.clear();
                    refreshDefaultPresets();
                    refreshTable();
                    clearEditor();
                    markDirty();
                });

        return page;
    }

    // ---- Commands ---------------------------------------------------------
    // MOCK: a fixed sample list per view. The real list will come from the
    // QActions each viewer already exposes (actionsMenuItems() & friends).
    static QList<CommandBinding> mockCommands(const QString& view) {
        QList<CommandBinding> list = {
            {"About OpenBC", "Help", true, false, "", "", "Displays program information, version number and copyright."},
            {"Check for Updates", "Help", true, false, "", "", "Checks whether a newer version of OpenBC is available."},
            {"Close Tab", "Session", true, false, "Ctrl+W", "Ctrl+W", "Closes the current tab."},
            {"Contents", "Help", true, false, "", "", "Opens the help contents."},
            {"Context Sensitive Help", "Help", true, false, "F1", "F1", "Opens help for the current view."},
            {"Edit Text File", "Tools", true, false, "", "", "Opens a text file for editing."},
            {"Exit", "Session", true, false, "", "", "Closes OpenBC."},
            {"New Folder Compare", "Session", true, true, "", "", "Starts a new folder comparison."},
            {"Options", "Tools", true, false, "", "", "Opens the Options dialog."},
        };
        if (view == "Folder Compare")
            list.append({"Expand All", "View", true, true, "", "", "Expands every folder in the comparison."});
        else if (view == "Text Compare")
            list.append({"Next Difference", "Actions", true, true, "F8", "F8", "Jumps to the next difference."});
        else if (view == "Picture Compare")
            list.append({"Zoom to Fit", "View", true, true, "", "", "Fits both pictures in the window."});
        return list;
    }

    QWidget* buildCommands() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(::openbc::i18n::t("common.toolbars_shortcuts_menus")));

        v->addWidget(new QLabel(::openbc::i18n::t("common.select_view")));
        auto* viewCombo = new QComboBox;
        viewCombo->addItems({"Home", "Folder Compare", "Text Compare", "Picture Compare", "3D Model Compare",
                             "Table Compare", "Registry Compare", "Hex Compare", "Media Compare"});
        viewCombo->setMinimumWidth(180);
        v->addWidget(viewCombo, 0, Qt::AlignLeft);

        auto* filter = new QLineEdit;
        filter->setPlaceholderText(::openbc::i18n::t("common.search_commands"));
        filter->setClearButtonEnabled(true);
        auto* head = new QHBoxLayout;
        head->addWidget(new QLabel(::openbc::i18n::t("common.commands")));
        head->addStretch(1);
        head->addWidget(filter);
        v->addLayout(head);

        auto* table = new QTableWidget(0, 4);
        table->setHorizontalHeaderLabels({"Name", "Menu", "Toolbar", "Shortcut"});
        table->verticalHeader()->hide();
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->horizontalHeader()->setStretchLastSection(true);
        table->setColumnWidth(0, 200);
        table->setColumnWidth(1, 120);
        table->setColumnWidth(2, 80);
        table->setMinimumHeight(220);
        v->addWidget(table, 1);

        auto* description = note(QString());
        v->addWidget(description);
        v->addWidget(new QLabel(::openbc::i18n::t("common.shortcut")));
        auto* shortcut = new QKeySequenceEdit;
        shortcut->setEnabled(false);
        auto* remove = new QPushButton(::openbc::i18n::t("common.remove_2"));
        auto* restore = new QPushButton(::openbc::i18n::t("common.default"));
        auto* shortcutRow = new QHBoxLayout;
        shortcutRow->addWidget(shortcut, 1);
        shortcutRow->addWidget(remove);
        shortcutRow->addWidget(restore);
        v->addLayout(shortcutRow);
        remove->setEnabled(false);
        restore->setEnabled(false);
        v->addWidget(rule());
        v->addWidget(note(::openbc::i18n::t("options.toolbar_moved")));   // labels / icon size: Appearance > Toolbars

        // Rows keep the binding's index in UserRole so sorting/filtering never
        // loses track of which CommandBinding a row edits.
        auto bindings = [this, viewCombo]() -> QList<CommandBinding>& {
            auto& list = draft_.commandsByView[viewCombo->currentText()];
            if (list.isEmpty()) list = mockCommands(viewCombo->currentText());
            return list;
        };
        auto setShortcutCell = [table](int row, const QString& text) {
            table->item(row, 3)->setText(text);
        };
        auto selectedIndex = [table]() {
            const auto rows = table->selectionModel()->selectedRows();
            return rows.isEmpty() ? -1 : table->item(rows.first().row(), 0)->data(Qt::UserRole).toInt();
        };
        auto selectedRow = [table]() {
            const auto rows = table->selectionModel()->selectedRows();
            return rows.isEmpty() ? -1 : rows.first().row();
        };

        auto populate = [=]() {
            QSignalBlocker block(table);
            table->setSortingEnabled(false);
            table->setRowCount(0);
            const QString needle = filter->text().trimmed();
            const auto& list = bindings();
            for (int i = 0; i < list.size(); ++i) {
                const auto& b = list[i];
                if (!needle.isEmpty() && !b.name.contains(needle, Qt::CaseInsensitive)) continue;
                const int row = table->rowCount();
                table->insertRow(row);
                auto* name = new QTableWidgetItem(b.name);
                name->setData(Qt::UserRole, i);
                auto* menu = new QTableWidgetItem(b.menu);
                menu->setCheckState(b.inMenu ? Qt::Checked : Qt::Unchecked);
                auto* toolbar = new QTableWidgetItem;
                toolbar->setCheckState(b.inToolbar ? Qt::Checked : Qt::Unchecked);
                auto* key = new QTableWidgetItem(b.shortcut);
                for (auto* item : {name, menu, toolbar, key}) item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                name->setFlags(name->flags() | Qt::ItemIsSelectable);
                menu->setFlags(menu->flags() | Qt::ItemIsUserCheckable);
                toolbar->setFlags(toolbar->flags() | Qt::ItemIsUserCheckable);
                table->setItem(row, 0, name);
                table->setItem(row, 1, menu);
                table->setItem(row, 2, toolbar);
                table->setItem(row, 3, key);
            }
            table->setSortingEnabled(true);
            table->sortByColumn(0, Qt::AscendingOrder);
            description->clear();
            shortcut->clear();
            shortcut->setEnabled(false);
            remove->setEnabled(false);
            restore->setEnabled(false);
        };

        connect(viewCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [populate](int) { populate(); });
        connect(filter, &QLineEdit::textChanged, this, [populate](const QString&) { populate(); });

        connect(table, &QTableWidget::itemSelectionChanged, this,
                [=]() {
                    const int index = selectedIndex();
                    const bool has = index >= 0;
                    shortcut->setEnabled(has);
                    remove->setEnabled(has);
                    restore->setEnabled(has);
                    if (!has) return;
                    const auto& b = bindings()[index];
                    description->setText(b.description);
                    QSignalBlocker block(shortcut);
                    shortcut->setKeySequence(QKeySequence(b.shortcut));
                });

        connect(table, &QTableWidget::itemChanged, this, [=](QTableWidgetItem* item) {
            if (item->column() != 1 && item->column() != 2) return;
            const int index = table->item(item->row(), 0)->data(Qt::UserRole).toInt();
            auto& b = bindings()[index];
            (item->column() == 1 ? b.inMenu : b.inToolbar) = item->checkState() == Qt::Checked;
            markDirty();
        });

        auto assign = [=](const QString& text) {
            const int index = selectedIndex();
            const int row = selectedRow();
            if (index < 0 || row < 0) return;
            bindings()[index].shortcut = text;
            QSignalBlocker block(table);
            setShortcutCell(row, text);
            QSignalBlocker blockEdit(shortcut);
            shortcut->setKeySequence(QKeySequence(text));
            markDirty();
        };
        connect(shortcut, &QKeySequenceEdit::editingFinished, this, [=]() {
            assign(shortcut->keySequence().toString(QKeySequence::PortableText));
        });
        connect(remove, &QPushButton::clicked, this, [assign]() { assign(QString()); });
        connect(restore, &QPushButton::clicked, this, [=]() {
            const int index = selectedIndex();
            if (index >= 0) assign(bindings()[index].defaultShortcut);
        });

        populate();
        return page;
    }

    // ---- Tweaks -----------------------------------------------------------
    QWidget* buildTweaks() {
        QVBoxLayout* v;
        auto* page = pageShell(&v);

        v->addWidget(heading(::openbc::i18n::t("common.check_for_updates")));
        auto* updates = check(::openbc::i18n::t("common.check_every"), &draft_.checkForUpdates);
        v->addWidget(updates);
        auto* row = new QHBoxLayout;
        row->setContentsMargins(22, 0, 0, 0);
        auto* days = spin(&draft_.updateIntervalDays, 1, 365);
        row->addWidget(days);
        row->addWidget(new QLabel("days"));
        row->addSpacing(24);
        row->addWidget(new QLabel(::openbc::i18n::t("common.last_checked", draft_.lastUpdateCheck)));
        row->addStretch(1);
        v->addLayout(row);
        days->setEnabled(draft_.checkForUpdates);
        connect(updates, &QCheckBox::toggled, days, &QWidget::setEnabled);

        v->addWidget(rule());
        v->addWidget(heading(::openbc::i18n::t("common.editor_display")));
        v->addWidget(check(::openbc::i18n::t("common.show_syntax_highlighting_on_difference_lines"), &draft_.syntaxHighlightOnDiffLines));
        v->addWidget(check(::openbc::i18n::t("common.use_crosshatching_for_lines_beyond_the"), &draft_.crosshatchBeyondEndOfFile));
        v->addWidget(check(::openbc::i18n::t("common.right_side_gutter_for_left_editor"), &draft_.rightGutterForLeftEditor));
        v->addWidget(check(::openbc::i18n::t("common.use_orphan_color"), &draft_.useOrphanColor));
        v->addWidget(new QLabel(::openbc::i18n::t("common.extra_line_spacing")));
        v->addLayout(withSuffix(spin(&draft_.extraLineSpacingPx, 0, 50), "pixels"));
        v->addWidget(new QLabel(::openbc::i18n::t("common.show_column_line_at")));
        v->addWidget(spin(&draft_.columnLineAt, 0, 999), 0, Qt::AlignLeft);
        v->addWidget(new QLabel(::openbc::i18n::t("common.dim_inactive_pane_by")));
        v->addLayout(withSuffix(spin(&draft_.dimInactivePanePercent, 0, 100), "%"));
        auto* mergeFont = check(::openbc::i18n::t("common.use_different_font_for_merge_input"), &draft_.useDifferentMergeInputFont);
        v->addWidget(mergeFont);
        auto* font = fontButton(&draft_.mergeInputFont);
        font->setEnabled(draft_.useDifferentMergeInputFont);
        connect(mergeFont, &QCheckBox::toggled, font, &QWidget::setEnabled);
        v->addWidget(font, 0, Qt::AlignLeft);

        v->addWidget(rule());
        v->addWidget(heading(::openbc::i18n::t("common.file_operations")));
        v->addWidget(check(::openbc::i18n::t("common.beep_after_long_file_operations"), &draft_.beepAfterLongFileOperations));
        v->addStretch(1);
        return page;
    }

    static QHBoxLayout* withSuffix(QWidget* widget, const QString& text) {
        auto* row = new QHBoxLayout;
        row->addWidget(widget);
        row->addWidget(new QLabel(text));
        row->addStretch(1);
        return row;
    }

    // ---- Placeholder pages (no design yet) --------------------------------
    QWidget* buildPlaceholder(const QString& title) {
        QVBoxLayout* v;
        auto* page = pageShell(&v);
        v->addWidget(heading(title));
        v->addWidget(note(::openbc::i18n::t("common.these_settings_are_not_available_yet")));
        v->addStretch(1);
        return page;
    }

    OptionsStore& store_;
    AppOptions draft_;
    QLineEdit* search_ = nullptr;
    QListWidget* pages_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QDialogButtonBox* buttons_ = nullptr;
    QPushButton* apply_ = nullptr;
    std::vector<QString> searchText_;
};

}  // namespace openbc::app