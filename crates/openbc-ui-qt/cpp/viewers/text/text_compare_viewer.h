// text_compare_viewer.h
// ---------------------------------------------------------------------------
// TextCompareViewer: the two-pane diff editor tab (toolbar, minimap, the two
// LineNumberEditor panes, the bottom DiffLinePreview console, and the
// FindReplaceBar). This revision gives each side its own undo/redo history
// and routes Ctrl+Z / Ctrl+Y to whichever pane currently has focus.
// ---------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPointer>
#include <QProcess>
#include <QUuid>
#include <QSet>
#include <QSignalBlocker>
#include <QThreadPool>
#include <QSplitter>
#include <QStringList>
#include <QStyle>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QTextFormat>
#include <QTextLayout>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QFile>
#include <QVBoxLayout>
#include <QVector>
#include <QWidget>
#include <functional>

#include "common/diff_algorithms.h"
#include "common/compare_status.h"
#include "common/diff_line_preview.h"
#include "common/diff_navigator.h"
#include "common/find_replace_bar.h"
#include "common/line_number_editor.h"
#include "common/minimap.h"
#include "common/path_selector.h"
#include "common/unsaved_changes_dialog.h"
#include "common/file_change_controller.h"
#include "common/compare_font.h"
#include "common/java_class_support.h"
#include "style/qt_style.h"
#include "options/text_font.h"
#include "common/archive_support.h"
#include "remote/remote_profile_store.h"
#include "remote/remote_vfs_bridge.h"
#include "viewers/text/engine/text_model.h"
#include "viewers/text/plain_text_editor_adapter.h"
#include "viewers/text/syntax_highlighter.h"
#include "i18n/i18n.h"

namespace openbc::app {

namespace icons = openbc::ui::icons;

class TextCompareViewer : public QWidget {
public:
    TextCompareViewer(const QString& leftPath, const QString& rightPath,
                    const QString& leftText, const QString& rightText, QWidget* parent = nullptr)
        : QWidget(parent), leftPath_(leftPath), rightPath_(rightPath),
                    leftRaw_(leftText), rightRaw_(rightText),
                    classFileCompare_(isJavaClassFilePath(leftPath) ||
                                      isJavaClassFilePath(rightPath)) {
        largeFileMode_ = shouldUseLargeFileMode(leftPath_, rightPath_, leftText, rightText);
        setObjectName("textCompareView");
        setFont(defaultCompareFont());
        buildUi();
        updateClassFileUi(/*resetDecompileMode=*/false);
        // Watch each side independently; loads are routed through the viewer so large local files
        // can be paged without first materializing their complete contents.
        changes_ = std::make_unique<FileChangeController>(
            this,
            [this](std::uint8_t side) {
                const QString& path = side == 0 ? leftPath_ : rightPath_;
                if (!path.isEmpty()) loadSide(side == 0, path);
            },
            /*wholeTab=*/false, [this]() { return confirmDiscard(); });
        changes_->track(0, leftPath_);
        changes_->track(1, rightPath_);
        connectSignals();
        autoShowRulesForLogs();
        if (largeFileMode_) {
            updateClassFileUi(/*resetDecompileMode=*/false);
            leftEditor_->setLargeContentMode(true);
            rightEditor_->setLargeContentMode(true);
            leftHighlighter_->setDeferred(true);
            rightHighlighter_->setDeferred(true);
            leftHighlighter_->setIncremental(true);
            rightHighlighter_->setIncremental(true);
            loadLargePage();
        } else if (leftRaw_.isNull() && rightRaw_.isNull() &&
                   (!leftPath_.isEmpty() || !rightPath_.isEmpty())) {
            showRawText();
            if (!leftPath_.isEmpty()) loadSide(true, leftPath_);
            if (!rightPath_.isEmpty()) loadSide(false, rightPath_);
        } else {
            showRawText();
            beginAsyncRebuild();
        }
    }

    QString title() const {
        const QString leftName = leftPath_.isEmpty() ? "(missing)" : QFileInfo(leftPath_).fileName();
        const QString rightName = rightPath_.isEmpty() ? "(missing)" : QFileInfo(rightPath_).fileName();
        return leftName + " <-> " + rightName;
    }

    QString instrumentationSessionId() const { return instrumentationSessionId_; }

    QString leftText() const { return leftPath_; }
    QString rightText() const { return rightPath_; }

    // The two panes behind the common ITextCompareEditor interface (same surface as the Virtual
    // editor). Diff navigation is wired to this viewer's own difference list.
    ITextCompareEditor& leftEditorInterface() { return adapterFor(leftAdapter_, leftEditor_); }
    ITextCompareEditor& rightEditorInterface() { return adapterFor(rightAdapter_, rightEditor_); }

    // Drop target entry point (common/drop_router.h): an empty argument leaves that side untouched.
    void applyDroppedPaths(const QString& left, const QString& right) {
        if (left.isEmpty() && right.isEmpty()) return;
        if (!confirmDiscard()) return;  // shared unsaved-changes dialog; true when nothing is dirty
        if (!left.isEmpty()) { leftSelector_->remember(left); leftSelector_->setText(left); loadSide(true, left); }
        if (!right.isEmpty()) { rightSelector_->remember(right); rightSelector_->setText(right); loadSide(false, right); }
    }

    // For the tab host: call before closing the tab. confirmClose() shows the shared two-sided
    // UnsavedChangesDialog (same one table / registry / media use) and returns false if the user cancels.
    bool hasUnsavedChanges() const { return sideDirty(true) || sideDirty(false); }
    bool confirmClose() { return confirmDiscard(); }

    void releaseLargeFileResources() {
        if (!largeFileMode_) return;
        largeFileMode_ = false;
        ++largePageGeneration_;
        ++loadGeneration_;
        largePageLoading_ = false;
        leftHighlighter_->setDeferred(true);
        rightHighlighter_->setDeferred(true);
        leftHighlighter_->clearCachedSpans();
        rightHighlighter_->clearCachedSpans();
        leftEditor_->clear();
        rightEditor_->clear();
        leftEditor_->setLineNumbers({});
        rightEditor_->setLineNumbers({});
        leftEditor_->setDiffData({}, {});
        rightEditor_->setDiffData({}, {});
        leftEditor_->setDirtyRows({});
        rightEditor_->setDirtyRows({});
        leftEditor_->setInlineDiffs({});
        rightEditor_->setInlineDiffs({});
        decltype(rows_){}.swap(rows_);
        decltype(groups_){}.swap(groups_);
        decltype(leftInline_){}.swap(leftInline_);
        decltype(rightInline_){}.swap(rightInline_);
        decltype(leftDiffSelections_){}.swap(leftDiffSelections_);
        decltype(rightDiffSelections_){}.swap(rightDiffSelections_);
        decltype(leftOriginal_){}.swap(leftOriginal_);
        decltype(rightOriginal_){}.swap(rightOriginal_);
        decltype(leftDirtyLines_){}.swap(leftDirtyLines_);
        decltype(rightDirtyLines_){}.swap(rightDirtyLines_);
        leftRaw_ = QString();
        rightRaw_ = QString();
        largeModel_.reset();          // unmaps both files and frees the line/diff indexes
        largeNextRow_ = 0;
        largeLeftLineCount_ = 0;
        largeRightLineCount_ = 0;
        currentRow_ = -1;
        miniMap_->setRows({});
        miniMap_->setDirtyRows({});
        miniMap_->setCurrentRow(-1);
        leftEditor_->setLargeContentMode(false);
        rightEditor_->setLargeContentMode(false);
        progress_->hide();
    }

    std::function<void()> onHomeRequested;
    std::function<void()> onSessionsRequested;
    std::function<void()> onTitleChanged;

    QList<QAction*> editMenuItems() const { return {undoAction_, redoAction_, saveAction_}; }
    QList<QAction*> searchMenuItems() const { return {findAction_, nextSectionAction_, prevSectionAction_}; }
    QList<QAction*> viewMenuItems() const {
        return {showAllAction_, showDiffsAction_, contextAction_, minorAction_,
                pixelMinimapAction_, formatAction_, decompileJavaAction_};
    }
    QAction* syntaxStyleMenuAction() const { return syntaxStyleMenu_->menuAction(); }
    QList<QAction*> actionsMenuItems() const { return {copyAction_, swapAction_, reloadAction_}; }

protected:
    // Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y are intercepted here *before*
    // QPlainTextEdit's own keyPressEvent can swallow them. They are then
    // routed to the focused pane's own history, so undoing the left pane
    // never touches the right pane's state.
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (manualAlignmentPending_ &&
            (watched == leftEditor_ || watched == rightEditor_ ||
             watched == leftEditor_->viewport() || watched == rightEditor_->viewport()) &&
            event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                LineNumberEditor* editor = watched == rightEditor_ || watched == rightEditor_->viewport()
                                                ? rightEditor_ : leftEditor_;
                const QPoint position = mouse->position().toPoint();
                const QPoint viewportPos = watched == editor->viewport()
                                               ? position
                                               : editor->viewport()->mapFrom(editor, position);
                completeManualAlignment(editor, editor->cursorForPosition(viewportPos).blockNumber());
                return true;
            }
        }
        if ((watched == leftEditor_ || watched == rightEditor_) &&
            event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (manualAlignmentPending_ && ke->key() == Qt::Key_Escape) {
                cancelManualAlignment();
                return true;
            }
            const QKeySequence seq(ke->key() | ke->modifiers());
            if (seq == QKeySequence::Undo) {
                undoFocusedSide();
                return true;
            }
            if (seq == QKeySequence::Redo ||
                seq == QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)) {
                redoFocusedSide();
                return true;
            }
        }
        return QWidget::eventFilter(watched, event);
    }

private:
    static constexpr quint64 kLargeCompareMemoryBudget = 300ULL * 1024 * 1024;
    static constexpr quint64 kMaxLargeCompareFileBytes = 500ULL * 1024 * 1024;
    static constexpr quint64 kEstimatedCompareBytesPerInputByte = 8;
    static constexpr int kLargePageLineCount = 512;
    static constexpr int kLargePageBoundaryCarryRows = 128;
    static constexpr int kLargeLineByteLimit = 64 * 1024;
    static constexpr qint64 kLargePageByteLimit = 4 * 1024 * 1024;

    static bool shouldUseLargeFileMode(const QString& leftPath, const QString& rightPath,
                                       const QString& leftText, const QString& rightText) {
        quint64 inputBytes = static_cast<quint64>(leftText.size()) * 2 +
                             static_cast<quint64>(rightText.size()) * 2;
        quint64 fileBytes = 0;
        bool hasLocalFile = false;
        for (const QString& path : {leftPath, rightPath}) {
            if (path.isEmpty()) continue;
            const QFileInfo info(path);
            if (info.exists() && info.isFile()) {
                hasLocalFile = true;
                fileBytes += static_cast<quint64>(info.size());
            }
        }
        if (!hasLocalFile) return false;
        inputBytes = qMax(inputBytes, fileBytes);
        // Diff rows and Qt text blocks can expand input several-fold; route to bounded pages
        // before the estimated viewer working set crosses its 300 MiB budget.
        return inputBytes > kLargeCompareMemoryBudget / kEstimatedCompareBytesPerInputByte;
    }

    // LARGE-FILE MODE (existing QPlainTextEdit editor).
    //
    // Alignment is computed ONCE, globally, by the Qt-independent engine (hash-indexed lines, patience /
    // histogram / Myers, memory-mapped files). The editor then receives the already-aligned rows in
    // pages of kLargePageLineCount rows. The previous implementation diffed each page on its own and
    // patched page boundaries with a 128-row heuristic, which drifted whenever an insertion or deletion
    // was larger than that window. No page boundary can influence alignment any more.
    //
    // Memory note: this editor still stores the loaded rows in one QTextDocument (inherent to
    // QPlainTextEdit). Per-row text copies are no longer kept in rows_/inline vectors beyond what the
    // document needs; files that do not fit comfortably should use the Virtual Editor (Tools > Options >
    // Text Compare), which never materialises the file.
    void loadLargePage() {
        if (!largeFileMode_ || largePageLoading_) return;
        if (largePageIndex_ < 0) {
            largePageIndex_ = 0;
            largeNextRow_ = 0;
            miniMap_->beginProgressiveRows();
        } else {
            if (largeModel_ && largeNextRow_ >= largeModel_->rowCount()) return;
            ++largePageIndex_;
        }
        largePageLoading_ = true;
        ++loadGeneration_;
        progress_->show();
        const int generation = ++largePageGeneration_;
        for (const QString& path : {leftPath_, rightPath_}) {
            if (!path.isEmpty() && (!QFileInfo(path).exists() || !QFileInfo(path).isFile())) {
                largePageLoading_ = false;
                progress_->hide();
                status_->setText(::openbc::i18n::t("text.large_file_mode_currently_requires_local"));
                return;
            }
        }
        for (const QString& path : {leftPath_, rightPath_}) {
            if (!path.isEmpty() && QFileInfo(path).size() > static_cast<qint64>(kMaxLargeCompareFileBytes)) {
                largePageLoading_ = false;
                progress_->hide();
                status_->setText(::openbc::i18n::t("text.the_existing_editor_supports_local_files"));
                setEditabilityIndicator(false, false);
                return;
            }
        }
        if (largeModel_) {
            appendNextLargeModelPage();
            return;
        }
        // First call: build the global alignment off the GUI thread.
        if (!largeLoader_) largeLoader_ = new TextModelLoader(this);
        largeLoader_->onProgress = [this, generation](const QString& phase, quint64 done, quint64 total) {
            if (generation != largePageGeneration_) return;
            status_->setText(::openbc::i18n::t("text.large_file_mode", phase, total ? done * 100 / total : 0));
        };
        largeLoader_->onFinished = [this, generation](std::shared_ptr<TextModel> model) {
            if (generation != largePageGeneration_ || !largeFileMode_) return;
            largeModel_ = std::move(model);
            appendNextLargeModelPage();
        };
        largeLoader_->onFailed = [this, generation](const QString& message) {
            if (generation != largePageGeneration_) return;
            largePageLoading_ = false;
            progress_->hide();
            status_->setText(::openbc::i18n::t("text.could_not_compare_large_files", message));
        };
        largeLoader_->start(leftPath_, rightPath_, ModelOptions{});
    }

    // Converts the next kLargePageLineCount aligned rows of the global model into editor rows.
    void appendNextLargeModelPage() {
        if (!largeModel_) return;
        const quint64 total = largeModel_->rowCount();
        if (largeNextRow_ >= total) {
            finishLargeFileLoading();
            return;
        }
        const quint64 first = largeNextRow_;
        const quint64 last = qMin<quint64>(total, first + static_cast<quint64>(kLargePageLineCount));
        const bool minor = minorAction_->isChecked();
        QVector<TextDiffLine> rows;
        rows.reserve(static_cast<int>(last - first));
        int leftConsumed = 0, rightConsumed = 0;
        const auto lineText = [this](Side side, qint64 line) {
            const LineWindow w = largeModel_->window(side, static_cast<quint64>(line), 0, kLargeLineByteLimit);
            return w.moreAfter ? w.text + QStringLiteral(" ... [line truncated at 64 KiB]") : w.text;
        };
        for (quint64 r = first; r < last; ++r) {
            const ModelRow m = largeModel_->row(r);
            TextDiffLine row;
            if (m.left >= 0) { row.left = lineText(Side::Left, m.left); row.leftNumber = static_cast<int>(m.left) + 1; ++leftConsumed; }
            if (m.right >= 0) { row.right = lineText(Side::Right, m.right); row.rightNumber = static_cast<int>(m.right) + 1; ++rightConsumed; }
            row.changed = m.kind != RowKind::Equal;
            row.whitespaceOnly = m.kind == RowKind::Replace && normalizedTextLine(row.left) == normalizedTextLine(row.right);
            if (minor && row.whitespaceOnly) row.changed = false;
            rows.push_back(std::move(row));
        }
        largeNextRow_ = last;
        const auto inlineDiffs = computeInlineDiffsForRows(rows, instrumentationSessionId_);
        appendLargeRows(std::move(rows), inlineDiffs, leftConsumed, rightConsumed);
        largePageLoading_ = false;
        progress_->hide();
        status_->setText(::openbc::i18n::t("text.large_file_mode_globally_aligned_of", largeNextRow_, total));
        if (largeNextRow_ < total) {
            const int generation = largePageGeneration_;
            QTimer::singleShot(0, this, [this, generation]() {
                if (generation == largePageGeneration_ && largeFileMode_ && !largePageLoading_) loadLargePage();
            });
        } else {
            finishLargeFileLoading();
        }
    }

    void appendLargeRows(QVector<TextDiffLine> rows,
                         const QPair<QVector<QVector<CharSegment>>,
                                     QVector<QVector<CharSegment>>>& inlineDiffs,
                         int leftConsumed, int rightConsumed) {
        if (rows.size() != inlineDiffs.first.size() ||
            rows.size() != inlineDiffs.second.size()) return;
        const int oldRowCount = rows_.size();
        const bool appendSeparator = oldRowCount > 0;
        const auto appendToEditor = [appendSeparator](LineNumberEditor* editor,
                                                       bool leftSide,
                                                       const QVector<TextDiffLine>& pageRows) {
            QTextCursor cursor(editor->document());
            cursor.movePosition(QTextCursor::End);
            if (appendSeparator) cursor.insertBlock();
            QVector<int> numbers;
            numbers.reserve(pageRows.size());
            for (int i = 0; i < pageRows.size(); ++i) {
                if (i > 0) cursor.insertBlock();
                cursor.insertText(leftSide ? pageRows[i].left : pageRows[i].right);
                numbers.push_back(leftSide ? pageRows[i].leftNumber : pageRows[i].rightNumber);
            }
            editor->appendLineNumbers(numbers);
            editor->document()->setModified(false);
        };
        applyingProgrammaticUpdate_ = true;
        appendToEditor(leftEditor_, true, rows);
        appendToEditor(rightEditor_, false, rows);
        applyingProgrammaticUpdate_ = false;

        rows_ += rows;
        miniMap_->appendProgressiveRows(rows);
        for (int i = oldRowCount; i < rows_.size(); ++i) {
            rows_[i].left.clear();
            rows_[i].right.clear();
        }
        leftInline_ += inlineDiffs.first;
        rightInline_ += inlineDiffs.second;
        largeLeftLineCount_ += leftConsumed;
        largeRightLineCount_ += rightConsumed;
        leftStructurallyEdited_ = false;
        rightStructurallyEdited_ = false;
        leftEditor_->setDiffData({}, {});
        rightEditor_->setDiffData({}, {});
        updateLargeVisibleDiffSelections();
        updateExtraSelections();
        updateMinimapViewport();
    }

    void finishLargeFileLoading() {
        largePageLoading_ = false;
        progress_->hide();
        status_->setText(::openbc::i18n::t("text.large_file_loaded_left_line_s", largeLeftLineCount_, largeRightLineCount_));
        leftHighlighter_->setIncremental(true);
        rightHighlighter_->setIncremental(true);
        leftHighlighter_->setDeferred(false);
        rightHighlighter_->setDeferred(false);
        miniMap_->setCurrentRow(currentRow_);
        updateLargeVisibleDiffSelections();
        updateExtraSelections();
        rehighlightVisibleBlocks();
    }

    // Whichever editor pane last actually held keyboard focus. Falls back
    // to the left pane if neither has ever been focused (e.g. only the
    // toolbar has focus), so Ctrl+Z still does something sensible.
    LineNumberEditor* focusedEditor() const {
        if (rightEditor_ && rightEditor_->hasFocus()) return rightEditor_;
        if (leftEditor_ && leftEditor_->hasFocus()) return leftEditor_;
        if (lastFocusedEditor_) return lastFocusedEditor_;
        return leftEditor_;
    }

    struct ManualAlignment {
        int leftNumber = 0;
        int rightNumber = 0;
    };

    void setManualAlignmentCursor(bool active) {
        const Qt::CursorShape shape = active ? Qt::CrossCursor : Qt::IBeamCursor;
        leftEditor_->setCursor(shape);
        rightEditor_->setCursor(shape);
        leftEditor_->viewport()->setCursor(shape);
        rightEditor_->viewport()->setCursor(shape);
    }

    void beginManualAlignment(bool sourceIsLeft, int row) {
        if (row < 0 || row >= rows_.size()) return;
        const int sourceNumber = sourceIsLeft ? rows_[row].leftNumber : rows_[row].rightNumber;
        if (sourceNumber == 0) {
            status_->setText(::openbc::i18n::t("text.align_manually_select_a_real_line"));
            return;
        }
        manualAlignmentPending_ = true;
        manualAlignmentSourceIsLeft_ = sourceIsLeft;
        manualAlignmentSourceNumber_ = sourceNumber;
        setManualAlignmentCursor(true);
        status_->setText(sourceIsLeft ? ::openbc::i18n::t("text.align_manually_select_the_matching_line")
                                      : ::openbc::i18n::t("text.align_manually_select_the_matching_line_2"));
    }

    void cancelManualAlignment() {
        manualAlignmentPending_ = false;
        setManualAlignmentCursor(false);
        status_->setText(::openbc::i18n::t("text.align_manually_cancelled"));
    }

    void completeManualAlignment(LineNumberEditor* editor, int row) {
        const bool targetIsLeft = editor == leftEditor_;
        if (targetIsLeft == manualAlignmentSourceIsLeft_) {
            status_->setText(::openbc::i18n::t("text.align_manually_select_the_other_editor"));
            return;
        }
        if (row < 0 || row >= rows_.size()) return;
        const int targetNumber = targetIsLeft ? rows_[row].leftNumber : rows_[row].rightNumber;
        if (targetNumber == 0) {
            status_->setText(::openbc::i18n::t("text.align_manually_select_a_real_line"));
            return;
        }

        ManualAlignment alignment;
        alignment.leftNumber = manualAlignmentSourceIsLeft_ ? manualAlignmentSourceNumber_ : targetNumber;
        alignment.rightNumber = manualAlignmentSourceIsLeft_ ? targetNumber : manualAlignmentSourceNumber_;

        QVector<ManualAlignment> proposed;
        for (const ManualAlignment& existing : manualAlignments_) {
            if (existing.leftNumber != alignment.leftNumber &&
                existing.rightNumber != alignment.rightNumber) {
                proposed.push_back(existing);
            }
        }
        proposed.push_back(alignment);
        std::sort(proposed.begin(), proposed.end(), [](const ManualAlignment& first,
                                                       const ManualAlignment& second) {
            return first.leftNumber < second.leftNumber;
        });
        for (int i = 1; i < proposed.size(); ++i) {
            if (proposed[i - 1].rightNumber >= proposed[i].rightNumber) {
                status_->setText(::openbc::i18n::t("text.align_manually_that_match_would_cross"));
                return;
            }
        }

        manualAlignments_ = proposed;
        manualAlignmentPending_ = false;
        setManualAlignmentCursor(false);
        rebuild();
        status_->setText(::openbc::i18n::t("text.manual_alignment_added_left_to_right", alignment.leftNumber, alignment.rightNumber));
    }

    void applyLanguageHighlighting() {
        // Full file names, so names without an extension (Makefile, Dockerfile, .bashrc) and
        // multi-part suffixes (view.html.erb) resolve; the backend picks the matching rule.
        const auto languageName = [this](const QString& path) {
            if (decompileJavaAction_ && decompileJavaAction_->isChecked() &&
                isJavaClassFilePath(path)) {
                return QFileInfo(path).completeBaseName() + QStringLiteral(".java");
            }
            return QFileInfo(path).fileName();
        };
        leftHighlighter_->setLanguage(languageName(leftPath_));
        rightHighlighter_->setLanguage(languageName(rightPath_));
        autoShowRulesForLogs();
    }

    // Log files: open the Rules bar (once per file pair) so the user can type samples to ignore
    // (timestamps, correlation ids, ...). The box shows suggestions as a placeholder until typing starts.
    // No rebuild: there is no rule text yet. Closing the bar is respected until the files change.
    void autoShowRulesForLogs() {
        if (!rulesAction_ || !ruleBar_ || !ruleEdit_) return;   // UI not built yet
        if (!isLogFile(leftPath_) && !isLogFile(rightPath_)) return;
        const QString key = qMin(leftPath_, rightPath_) + QLatin1Char('\n') + qMax(leftPath_, rightPath_);
        if (key == rulesAutoKey_) return;
        rulesAutoKey_ = key;
        ruleEdit_->setPlaceholderText(logRulesPlaceholder());
        if (!rulesAction_->isChecked()) {
            const QSignalBlocker blocker(rulesAction_);
            rulesAction_->setChecked(true);
            ruleBar_->setVisible(true);
        }
    }

    void updateClassFileUi(bool resetDecompileMode) {
        const bool hasClassFile = isJavaClassFilePath(leftPath_) ||
                                  isJavaClassFilePath(rightPath_);
        const bool modeChanged = classFileCompare_ != hasClassFile;
        classFileCompare_ = hasClassFile;
        if (decompileJavaAction_) {
            const QSignalBlocker blocker(decompileJavaAction_);
            decompileJavaAction_->setVisible(classFileCompare_);
            if (resetDecompileMode || modeChanged)
                decompileJavaAction_->setChecked(classFileCompare_);
        }
        const bool readOnly = classFileCompare_ || largeFileMode_;
        if (leftEditor_) {
            leftEditor_->setReadOnly(readOnly);
            leftEditor_->setArrowsEnabled(!readOnly);
        }
        if (rightEditor_) {
            rightEditor_->setReadOnly(readOnly);
            rightEditor_->setArrowsEnabled(!readOnly);
        }
        if (preview_) preview_->setEditingEnabled(!readOnly);
        if (findBar_) findBar_->setReadOnly(readOnly);
        if (saveAction_) saveAction_->setEnabled(!readOnly);
        if (undoAction_) undoAction_->setEnabled(!readOnly);
        if (redoAction_) redoAction_->setEnabled(!readOnly);
        if (copyAction_) copyAction_->setEnabled(!readOnly);
        if (leftSaveButton_) leftSaveButton_->setEnabled(!readOnly);
        if (rightSaveButton_) rightSaveButton_->setEnabled(!readOnly);
        if (swapAction_) swapAction_->setEnabled(!largeFileMode_ && !classFileCompare_);
        setEditabilityIndicator(!readOnly, true);
        updateUndoRedoActions();
    }

    void applyEditabilityIndicatorStyle() {
        if (!statusIndicator_) return;
        statusIndicator_->setStyleSheet(compare_status::badgeStyle(editable_, editabilityFlashOn_));
    }

    void setEditabilityIndicator(bool editable, bool flash) {
        if (!statusIndicator_) return;
        if (editabilityKnown_ && editable_ == editable && !flash) return;
        const bool changed = editabilityKnown_ && editable_ != editable;
        editabilityKnown_ = true;
        editable_ = editable;
        const int generation = ++editabilityTransitionGeneration_;
        if (editabilityFlashTimer_) editabilityFlashTimer_->stop();
        editabilityFlashOn_ = flash && changed;
        statusIndicator_->setText(compare_status::badgeText(editable));
        applyEditabilityIndicatorStyle();
        if (!editabilityFlashOn_ || !editabilityFlashTimer_) return;
        editabilityFlashTimer_->start(250);
        QTimer::singleShot(3000, this, [this, generation]() {
            if (generation != editabilityTransitionGeneration_) return;
            if (editabilityFlashTimer_) editabilityFlashTimer_->stop();
            editabilityFlashOn_ = false;
            applyEditabilityIndicatorStyle();
        });
    }

    void reloadClassFiles() {
        if (!classFileCompare_) return;
        if (isJavaClassFilePath(leftPath_)) loadSide(true, leftPath_);
        if (isJavaClassFilePath(rightPath_)) loadSide(false, rightPath_);
        applyLanguageHighlighting();
    }

    void setHighlightStyle(SyntaxHighlighter::Style style) {
        applyingProgrammaticUpdate_ = true;
        leftHighlighter_->setStyle(style);
        rightHighlighter_->setStyle(style);
        applyingProgrammaticUpdate_ = false;
        rehighlightVisibleBlocks();
    }

    void computeInlineDiffs(const QVector<TextDiffLine>& rows) {
        const auto diffs = computeInlineDiffsForRows(rows, instrumentationSessionId_);
        leftInline_ = diffs.first;
        rightInline_ = diffs.second;
    }

    void setEditorText(LineNumberEditor* editor, const QString& text) {
        editor->setPlainText(text);
        editor->applyEditorFont(currentTextFont());
    }

    QFont currentTextFont() const {
        QFont editorFont = TextFont::instance().font();
        if (fontSizeOffset_ != 0 && editorFont.pointSizeF() > 0) {
            editorFont.setPointSizeF(qBound(6.0, editorFont.pointSizeF() + fontSizeOffset_, 48.0));
        }
        return editorFont;
    }

    void adjustFontSize(int amount) {
        const QFont baseFont = TextFont::instance().font();
        if (baseFont.pointSizeF() <= 0) return;
        const qreal currentSize = currentTextFont().pointSizeF();
        const qreal nextSize = qBound(6.0, currentSize + amount, 48.0);
        if (qFuzzyCompare(currentSize, nextSize)) return;
        fontSizeOffset_ = nextSize - baseFont.pointSizeF();
        applyTextFont();
    }

    void applyTextFont() {
        const bool wasApplyingProgrammaticUpdate = applyingProgrammaticUpdate_;
        applyingProgrammaticUpdate_ = true;
        clearJavaDiffRowHeights();
        const QFont editorFont = currentTextFont();
        leftEditor_->applyEditorFont(editorFont);
        rightEditor_->applyEditorFont(editorFont);
        if (preview_) preview_->setPreviewFont(editorFont);
        synchronizeJavaDiffRowHeights();
        if (!rows_.isEmpty()) {
            computeDiffSelections(rows_);
            updateExtraSelections();
        }
        leftEditor_->viewport()->update();
        rightEditor_->viewport()->update();
        applyingProgrammaticUpdate_ = wasApplyingProgrammaticUpdate;
    }

    static QPair<QVector<QVector<CharSegment>>, QVector<QVector<CharSegment>>>
    computeInlineDiffsForRows(const QVector<TextDiffLine>& rows, const QString& sessionId) {
        QPair<QVector<QVector<CharSegment>>, QVector<QVector<CharSegment>>> result;
        auto& left = result.first;
        auto& right = result.second;
        left.reserve(rows.size());
        right.reserve(rows.size());
        for (const TextDiffLine& row : rows) {
            if (row.changed && row.leftNumber > 0 && row.rightNumber > 0) {
                const InlineDiff diff = computeInlineDiff(row.left, row.right, sessionId);
                left.push_back(diff.left);
                right.push_back(diff.right);
            } else {
                left.push_back({});
                right.push_back({});
            }
        }
        return result;
    }

    void showRawText() {
        applyingProgrammaticUpdate_ = true;
        leftHighlighter_->setDeferred(true);
        rightHighlighter_->setDeferred(true);
        setEditorText(leftEditor_, leftRaw_.isNull() ? leftOriginal_.join('\n') : leftRaw_);
        setEditorText(rightEditor_, rightRaw_.isNull() ? rightOriginal_.join('\n') : rightRaw_);
        leftEditor_->setLineNumbers(QVector<int>::fromList(
            [&]() { QList<int> values; for (int i = 1; i <= leftOriginal_.size(); ++i) values << i; return values; }()));
        rightEditor_->setLineNumbers(QVector<int>::fromList(
            [&]() { QList<int> values; for (int i = 1; i <= rightOriginal_.size(); ++i) values << i; return values; }()));
        leftEditor_->setDiffData({}, {});
        rightEditor_->setDiffData({}, {});
        leftEditor_->resetEditTracking({});
        rightEditor_->resetEditTracking({});
        applyingProgrammaticUpdate_ = false;
    }

    // Tells each pane which of its blocks are alignment padding (no line of
    // that file) so edits never turn padding into real blank lines.
    void registerFillerRows() {
        QVector<bool> leftFiller;
        QVector<bool> rightFiller;
        leftFiller.reserve(rows_.size());
        rightFiller.reserve(rows_.size());
        for (const auto& row : rows_) {
            leftFiller << (row.leftNumber <= 0 && row.left.isEmpty());
            rightFiller << (row.rightNumber <= 0 && row.right.isEmpty());
        }
        leftEditor_->resetEditTracking(leftFiller);
        rightEditor_->resetEditTracking(rightFiller);
    }

    void beginAsyncRebuild() {
        if (largeFileMode_) {
            status_->setText(::openbc::i18n::t("text.large_file_blocks_are_matched_once"));
            return;
        }
        const int generation = ++loadGeneration_;
        const QString leftText = leftRaw_.isNull() ? leftOriginal_.join('\n') : leftRaw_;
        const QString rightText = rightRaw_.isNull() ? rightOriginal_.join('\n') : rightRaw_;
        const bool minor = minorAction_->isChecked();
        const QString ignoreSample = activeIgnoreSample();
        const QString sessionId = instrumentationSessionId_;
        const bool deferHighlighting = leftText.size() + rightText.size() > 4 * 1024 * 1024;
        progress_->show();
        status_->setText(::openbc::i18n::t("text.loading_comparison_line_s_read", "pending", "pending"));

        const QPointer<TextCompareViewer> view(this);
        QThreadPool::globalInstance()->start(
            [view, generation, leftText, rightText, minor, ignoreSample, deferHighlighting,
             sessionId]() {
            const QStringList left = leftText.split('\n');
            const QStringList right = rightText.split('\n');
            QVector<TextDiffLine> rows = alignTextLines(left, right, ignoreSample, sessionId);
            if (minor) {
                for (auto& row : rows) {
                    if (row.whitespaceOnly) row.changed = false;
                }
            }
            const auto inlineDiffs = computeInlineDiffsForRows(rows, sessionId);
            if (!view) return;
            QMetaObject::invokeMethod(view, [view, generation, deferHighlighting, left, right,
                                             rows = std::move(rows),
                                             inlineDiffs = std::move(inlineDiffs)]() mutable {
                if (!view || generation != view->loadGeneration_) return;
                view->leftOriginal_ = left;
                view->rightOriginal_ = right;
                view->leftRaw_.clear();
                view->rightRaw_.clear();
                view->rows_ = view->visibleRows(rows);
                view->leftInline_ = inlineDiffs.first;
                view->rightInline_ = inlineDiffs.second;
                if (view->rows_.size() != inlineDiffs.first.size()) {
                    view->computeInlineDiffs(view->rows_);
                }
                view->applyRows(deferHighlighting);
                view->progress_->hide();
                view->pushSideHistory(/*left=*/true);
                view->pushSideHistory(/*left=*/false);
            }, Qt::QueuedConnection);
        });
    }

    void applyRows(bool deferHighlighting, bool resetScroll = false) {
        const CursorSnapshot leftSnap = resetScroll ? CursorSnapshot{} : captureCursor(leftEditor_);
        const CursorSnapshot rightSnap = resetScroll ? CursorSnapshot{} : captureCursor(rightEditor_);
        groups_ = groupDiffRows(rows_);

        QStringList leftLines;
        QStringList rightLines;
        QVector<int> leftNumbers;
        QVector<int> rightNumbers;
        int differenceCount = 0;
        int sectionCount = 0;
        bool inSection = false;
        for (const auto& row : rows_) {
            leftLines << row.left;
            rightLines << row.right;
            leftNumbers << row.leftNumber;
            rightNumbers << row.rightNumber;
            if (row.changed) {
                ++differenceCount;
                if (!inSection) ++sectionCount;
                inSection = true;
            } else {
                inSection = false;
            }
        }

        applyingProgrammaticUpdate_ = true;
        setEditorText(leftEditor_, leftLines.join('\n'));
        setEditorText(rightEditor_, rightLines.join('\n'));
        leftStructurallyEdited_ = false;
        rightStructurallyEdited_ = false;
        leftEditor_->document()->setModified(false);
        rightEditor_->document()->setModified(false);
        currentRow_ = -1;
        preview_->clear();
        restoreCursors(leftSnap, rightSnap);
        leftEditor_->setLineNumbers(leftNumbers);
        rightEditor_->setLineNumbers(rightNumbers);
        registerFillerRows();
        leftEditor_->setDiffData(rows_, groups_);
        rightEditor_->setDiffData(rows_, groups_);
        leftEditor_->setInlineDiffs(leftInline_);
        rightEditor_->setInlineDiffs(rightInline_);
        leftHighlighter_->refreshInlineDiffs();
        rightHighlighter_->refreshInlineDiffs();
        synchronizeJavaDiffRowHeights();
        applyingProgrammaticUpdate_ = false;
        leftHighlighter_->setDeferred(deferHighlighting);
        rightHighlighter_->setDeferred(deferHighlighting);
        computeDiffSelections(rows_);
        miniMap_->setRows(rows_);
        miniMap_->setCurrentRow(currentRow_);
        refreshDirtyIndicators();
        updateMinimapViewport();
        refreshSideHeader(true);
        refreshSideHeader(false);
        status_->setText(compare_status::summaryText(sectionCount, rows_.size(), differenceCount));
        if (diffNavigator_) diffNavigator_->setEnabled(sectionCount > 0);
    }

    QWidget* buildSideHeader(bool left) {
        auto* frame = new QFrame(this);
        frame->setObjectName("sideHeader");
        auto* layout = new QVBoxLayout(frame);
        layout->setContentsMargins(8, 4, 8, 4);
        layout->setSpacing(2);

        auto* pathRow = new QHBoxLayout;
        pathRow->setContentsMargins(0, 0, 0, 0);
        pathRow->setSpacing(4);
        PathSelector*& selector = left ? leftSelector_ : rightSelector_;
        QToolButton*& saveButton = left ? leftSaveButton_ : rightSaveButton_;
        selector = new PathSelector(PathSelector::Mode::File, left ? "Left" : "Right", frame,
                                    /*showUp=*/false, "All files (*.*)", /*enableRemote=*/true,
                                    &sharedVfsBridge());
        selector->combo()->setObjectName("sidePath");
        selector->onBrowsed = [this, left](const QString& path) {
            // Loading replaces this side's text: offer to save first (both sides are listed, like on close).
            if (sideDirty(left) && !confirmDiscard()) {
                PathSelector* sel = left ? leftSelector_ : rightSelector_;
                const QSignalBlocker block(sel->combo());
                sel->combo()->setEditText(left ? leftPath_ : rightPath_);  // put the old path back
                return;
            }
            loadSide(left, path);
        };
        pathRow->addWidget(selector, 1);
        saveButton = new QToolButton(frame);
        saveButton->setObjectName("saveSideBtn");
        saveButton->setIcon(icons::glyph(icons::Glyph::Save));
        saveButton->setIconSize(QSize(15, 15));
        saveButton->setToolTip(left ? ::openbc::i18n::t("text.save_left_file_ctrl_s_while")
                                    : ::openbc::i18n::t("text.save_right_file_ctrl_s_while"));
        saveButton->setCursor(Qt::PointingHandCursor);
        connect(saveButton, &QToolButton::clicked, this, [this, left]() {
            syncFromEditors();
            saveSide(left);
        });
        pathRow->addWidget(saveButton, 0);
        layout->addLayout(pathRow);

        QLabel*& attrsLabel = left ? leftAttrsLabel_ : rightAttrsLabel_;
        attrsLabel = new QLabel(frame);
        attrsLabel->setObjectName("sideAttrs");
        layout->addWidget(attrsLabel);

        refreshSideHeader(left);
        return frame;
    }

    // Bytes the side will have once saved: the in-memory lines joined with '\n', as saveSide()
    // writes them. (The header used to show the size on disk, so after copying content to the
    // other side the two sizes kept differing until the file was saved.)
    qint64 currentContentBytes(bool left) const {
        const QStringList& lines = left ? leftOriginal_ : rightOriginal_;
        qint64 bytes = qMax(0, static_cast<int>(lines.size()) - 1);  // the line breaks
        for (const QString& line : lines) bytes += line.toUtf8().size();
        return bytes;
    }

    // `recomputeSize` false = keep the cached in-memory size (per-keystroke refreshes; the
    // debounced sync that follows refreshes it for real).
    void refreshSideHeader(bool left, bool recomputeSize = true) {
        const QString& path = left ? leftPath_ : rightPath_;
        PathSelector* selector = left ? leftSelector_ : rightSelector_;
        QLabel* attrsLabel = left ? leftAttrsLabel_ : rightAttrsLabel_;
        QToolButton* saveButton = left ? leftSaveButton_ : rightSaveButton_;
        if (!selector || !attrsLabel) return;

        const QFileInfo info(path);
        selector->setText(path);
        selector->combo()->setToolTip(path);

        if (info.exists()) {
            const QString modified = info.lastModified().toString("M/d/yyyy h:mm:ss AP");
            qint64& cachedBytes = left ? leftBytes_ : rightBytes_;
            qint64 shownBytes = info.size();
            if (sideDirty(left)) {
                if (recomputeSize || cachedBytes < 0) cachedBytes = currentContentBytes(left);
                shownBytes = cachedBytes;  // what is on screen, not the stale file on disk
            } else {
                cachedBytes = -1;
            }
            const QString size = QLocale().toString(shownBytes) + " bytes";
            const QString lineEnding = detectLineEnding(left);
            attrsLabel->setText(QString("%1    %2    %3    %4")
                                     .arg(modified, size, "UTF-8", lineEnding));
        } else {
            attrsLabel->setText(path.isEmpty() ? ::openbc::i18n::t("text.missing_on_this_side") : ::openbc::i18n::t("text.unavailable"));
        }
        if (saveButton) {
            // A side is "unsaved" if it has copied-but-not-saved rows *or* if the
            // user has edited it by hand at all since the last load/save. The
            // leftDirtyLines_/rightDirtyLines_ sets only cover the copy-to-other
            // -side path (they drive the green row highlight), so without the
            // extra unsaved flags manual typing would leave the button grey.
            const bool dirty = (left ? leftUnsaved_ : rightUnsaved_) ||
                            !(left ? leftDirtyLines_ : rightDirtyLines_).isEmpty();
            static const QColor kDirtyBlue(0x4e, 0x9c, 0xff);
            static const QColor kCleanInk(0xdd, 0xe0, 0xee);
            saveButton->setIcon(icons::saveIcon(dirty ? kDirtyBlue : kCleanInk));
            saveButton->setProperty("dirty", dirty);
            saveButton->setToolTip(
                dirty ? ::openbc::i18n::t("common.unsaved_changes_on_this_side_click")
                    : (left ? ::openbc::i18n::t("text.save_left_file_ctrl_s_while")
                            : ::openbc::i18n::t("text.save_right_file_ctrl_s_while")));
            saveButton->style()->unpolish(saveButton);
            saveButton->style()->polish(saveButton);
        }
    }

    QString detectLineEnding(bool left) const {
        const QStringList& lines = left ? leftOriginal_ : rightOriginal_;
        for (const QString& line : lines) {
            if (line.endsWith('\r')) return "PC";
        }
        return lines.size() > 1 ? "Unix" : "PC";
    }

    void buildUi() {
        using icons::Glyph;
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        toolbar_ = new QToolBar(this);
        toolbar_->setObjectName("textCompareToolbar");
        toolbar_->setMovable(false);
        toolbar_->setFloatable(false);
        ::openbc::ui::toolbar::apply(toolbar_);  // look = Tools > Options > Appearance

        homeAction_ = toolbar_->addAction(icons::glyph(Glyph::Home), ::openbc::i18n::t("tab.home"));
        sessionsAction_ = toolbar_->addAction(icons::glyph(Glyph::Sessions), ::openbc::i18n::t("common.sessions"));
        toolbar_->addSeparator();

        auto* viewGroup = new QActionGroup(this);
        viewGroup->setExclusive(true);
        showAllAction_ = toolbar_->addAction(icons::glyph(Glyph::ShowAll), ::openbc::i18n::t("text.all"));
        showDiffsAction_ = toolbar_->addAction(icons::glyph(Glyph::ShowDiffs), ::openbc::i18n::t("text.diffs"));
        contextAction_ = toolbar_->addAction(icons::glyph(Glyph::Context), ::openbc::i18n::t("text.context"));
        for (QAction* action : {showAllAction_, showDiffsAction_, contextAction_}) {
            action->setCheckable(true);
            viewGroup->addAction(action);
        }
        showAllAction_->setChecked(true);
        toolbar_->addSeparator();

        minorAction_ = toolbar_->addAction(icons::glyph(Glyph::Minor), ::openbc::i18n::t("text.minor"));
        minorAction_->setCheckable(true);
        minorAction_->setToolTip(::openbc::i18n::t("text.treat_whitespace_only_differences_as_unimportant"));
        rulesAction_ = toolbar_->addAction(icons::glyph(Glyph::Rules), ::openbc::i18n::t("text.rules"));
        rulesAction_->setCheckable(true);
        rulesAction_->setToolTip(::openbc::i18n::t("text.ignore_matching_samples_such_as_timestamps"));
        formatAction_ = toolbar_->addAction(icons::glyph(Glyph::Format), ::openbc::i18n::t("text.word_wrap"));
        formatAction_->setCheckable(true);
        formatAction_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Z));
        formatAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        formatAction_->setToolTip(::openbc::i18n::t("text.wrap_long_lines_alt_z"));
        addAction(formatAction_);
        decompileJavaAction_ = toolbar_->addAction(::openbc::i18n::t("text.java_source"));
        decompileJavaAction_->setCheckable(true);
        decompileJavaAction_->setChecked(classFileCompare_);
        decompileJavaAction_->setVisible(classFileCompare_);
        decompileJavaAction_->setToolTip(
            ::openbc::i18n::t("text.show_decompiled_java_source_turn_off"));
        connect(decompileJavaAction_, &QAction::toggled, this, [this](bool) {
            reloadClassFiles();
        });
        toolbar_->addSeparator();

        pixelMinimapAction_ = toolbar_->addAction(icons::glyph(Glyph::MinimapPixel), ::openbc::i18n::t("common.minimap"));
        pixelMinimapAction_->setCheckable(true);
        pixelMinimapAction_->setToolTip(
            ::openbc::i18n::t("common.minimap_one_pixel_thin_line_per"));
        pixelMinimapAction_->setChecked(true);
        findAction_ = toolbar_->addAction(icons::glyph(Glyph::Find), ::openbc::i18n::t("common.find"));
        findAction_->setShortcut(QKeySequence::Find);
        findAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        findAction_->setToolTip(::openbc::i18n::t("text.find_replace_ctrl_f"));
        addAction(findAction_);
        toolbar_->addSeparator();

        copyAction_ = toolbar_->addAction(icons::glyph(Glyph::CopyLine), ::openbc::i18n::t("common.copy"));
        copyAction_->setToolTip(::openbc::i18n::t("text.copy_the_current_change_to_the"));
        toolbar_->addSeparator();

        nextSectionAction_ = toolbar_->addAction(icons::glyph(Glyph::NextSection), ::openbc::i18n::t("common.next_section"));
        prevSectionAction_ = toolbar_->addAction(icons::glyph(Glyph::PrevSection), ::openbc::i18n::t("common.prev_section"));
        toolbar_->addSeparator();

        swapAction_ = toolbar_->addAction(icons::glyph(Glyph::Swap), ::openbc::i18n::t("common.swap"));
        reloadAction_ = toolbar_->addAction(icons::glyph(Glyph::Refresh), ::openbc::i18n::t("common.reload"));
        root->addWidget(toolbar_);

        auto* header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(1);
        header->addWidget(buildSideHeader(/*left=*/true), 1);
        header->addWidget(buildSideHeader(/*left=*/false), 1);
        root->addLayout(header);

        auto* editors = new QSplitter(Qt::Horizontal, this);
        editors->setChildrenCollapsible(false);

        auto* leftPane = new QWidget(editors);
        auto* leftLayout = new QHBoxLayout(leftPane);
        leftLayout->setContentsMargins(0, 0, 0, 0);
        leftLayout->setSpacing(0);
        miniMap_ = new DifferenceOverview(leftPane, true);
        leftEditor_ = new LineNumberEditor(LineNumberEditor::GutterSide::Left,
                                           LineNumberEditor::GutterSide::Right, leftPane);
        leftLayout->addWidget(miniMap_);
        leftLayout->addWidget(leftEditor_, 1);

        auto* rightPane = new QWidget(editors);
        auto* rightLayout = new QHBoxLayout(rightPane);
        rightLayout->setContentsMargins(0, 0, 0, 0);
        rightLayout->setSpacing(0);
        rightEditor_ = new LineNumberEditor(LineNumberEditor::GutterSide::Right,
                                            LineNumberEditor::GutterSide::Left, rightPane);
        rightEditor_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        rightLayout->addWidget(rightEditor_, 1);

        // Intercept Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z on both editors before
        // their own keyPressEvent can swallow them.
        leftEditor_->installEventFilter(this);
        rightEditor_->installEventFilter(this);
        leftEditor_->viewport()->installEventFilter(this);
        rightEditor_->viewport()->installEventFilter(this);

        // Undo/redo is driven by this view's own per-side snapshot
        // histories, which survive rebuild()'s setPlainText() calls.
        // Disable the native stacks so the two systems don't fight.
        leftEditor_->setUndoRedoEnabled(false);
        rightEditor_->setUndoRedoEnabled(false);

        leftHighlighter_ = new SyntaxHighlighter(leftEditor_->document(), instrumentationSessionId_);
        rightHighlighter_ = new SyntaxHighlighter(rightEditor_->document(), instrumentationSessionId_);
        leftHighlighter_->setInlineDiffProvider([this](int block) {
            return block >= 0 && block < leftInline_.size() ? leftInline_[block]
                                                             : QVector<CharSegment>();
        });
        rightHighlighter_->setInlineDiffProvider([this](int block) {
            return block >= 0 && block < rightInline_.size() ? rightInline_[block]
                                                              : QVector<CharSegment>();
        });
        applyLanguageHighlighting();

        // Font and diff colours come from Tools > Options > Appearance; re-applied on every change.
        TextFont::instance().subscribe(this, [this]() {
            applyTextFont();
        });

        syntaxStyleMenu_ = new QMenu(::openbc::i18n::t("text.syntax_style"), this);
        auto* syntaxMenu = syntaxStyleMenu_->addMenu(::openbc::i18n::t("common.syntax_highlighting"));
        auto* syntaxGroup = new QActionGroup(this);
        syntaxGroup->setExclusive(true);
        syntaxAutoAction_ = syntaxMenu->addAction(::openbc::i18n::t("text.automatic"));
        syntaxAutoAction_->setCheckable(true);
        syntaxAutoAction_->setChecked(true);
        syntaxPlainAction_ = syntaxMenu->addAction(::openbc::i18n::t("text.plain_text"));
        syntaxPlainAction_->setCheckable(true);
        syntaxGroup->addAction(syntaxAutoAction_);
        syntaxGroup->addAction(syntaxPlainAction_);

        auto* styleMenu = syntaxStyleMenu_->addMenu(::openbc::i18n::t("text.editor_style"));
        auto* styleGroup = new QActionGroup(this);
        styleGroup->setExclusive(true);
        vscodeDarkStyleAction_ = styleMenu->addAction(::openbc::i18n::t("text.vs_code_dark"));
        vibrantStyleAction_ = styleMenu->addAction(::openbc::i18n::t("text.vibrant"));
        classicStyleAction_ = styleMenu->addAction(::openbc::i18n::t("text.classic"));
        contrastStyleAction_ = styleMenu->addAction(::openbc::i18n::t("text.high_contrast"));
        for (QAction* action : {vibrantStyleAction_, classicStyleAction_, contrastStyleAction_,
                    vscodeDarkStyleAction_}) {
            action->setCheckable(true);
            styleGroup->addAction(action);
        }
        vscodeDarkStyleAction_->setChecked(true);

        editors->addWidget(leftPane);
        editors->addWidget(rightPane);
        editors->setStretchFactor(0, 1);
        editors->setStretchFactor(1, 1);
        root->addWidget(editors, 1);

        findBar_ = new FindReplaceBar(this);
        findBar_->setEditors(leftEditor_, rightEditor_);
        root->addWidget(findBar_);

        preview_ = new DiffLinePreview(this);
        preview_->setSessionId(instrumentationSessionId_);
        preview_->setPreviewFont(TextFont::instance().font());  // same font and size as the editors
        root->addWidget(preview_);

        // Sidebar on the right edge of the right editor with the previous / next section buttons.
        diffNavigator_ = new DiffNavigator(rightPane);
        rightLayout->addWidget(diffNavigator_);
        diffNavigator_->onPrevious = [this]() { jumpToSection(-1); };
        diffNavigator_->onNext = [this]() { jumpToSection(1); };
        diffNavigator_->setEnabled(false);

        ruleBar_ = new QFrame(this);
        ruleBar_->setObjectName("compareRuleBar");
        auto* ruleLayout = new QHBoxLayout(ruleBar_);
        ruleLayout->setContentsMargins(8, 4, 8, 4);
        ruleLayout->setSpacing(6);
        ruleLayout->addWidget(new QLabel(::openbc::i18n::t("text.rules_2"), ruleBar_));
        ruleEdit_ = new QLineEdit(ruleBar_);
        ruleEdit_->setObjectName("compareRuleInput");
        ruleEdit_->setPlaceholderText(::openbc::i18n::t("text.timestamp_correlation_id_pod_123_or"));
        ruleEdit_->setToolTip(::openbc::i18n::t("text.separate_samples_with_commas_use_two"));
        ruleLayout->addWidget(ruleEdit_, 1);
        ruleClose_ = new QToolButton(ruleBar_);
        ruleClose_->setText(QString::fromUtf8("\u2715"));
        ruleClose_->setToolTip(::openbc::i18n::t("text.close_rules"));
        ruleClose_->setAutoRaise(true);
        ruleLayout->addWidget(ruleClose_);
        root->addWidget(ruleBar_);
        ruleBar_->hide();

        auto* statusBar = new QWidget(this);
        auto* statusLayout = new QHBoxLayout(statusBar);
        statusLayout->setContentsMargins(6, 2, 6, 2);
        statusLayout->setSpacing(8);
        status_ = new QLabel(statusBar);
        status_->setObjectName("compareStatus");
        statusLayout->addWidget(status_, 1);
        statusIndicator_ = new QLabel(statusBar);
        statusIndicator_->setObjectName("textEditabilityStatus");
        statusLayout->addWidget(statusIndicator_);
        editabilityFlashTimer_ = new QTimer(this);
        connect(editabilityFlashTimer_, &QTimer::timeout, this, [this]() {
            editabilityFlashOn_ = !editabilityFlashOn_;
            applyEditabilityIndicatorStyle();
        });
        root->addWidget(statusBar);
        progress_ = new QProgressBar(this);
        progress_->setObjectName("compareProgress");
        progress_->setRange(0, 0);
        progress_->setTextVisible(false);
        progress_->setFixedHeight(3);
        progress_->hide();
        root->addWidget(progress_);

        leftEditor_->setContextMenuPolicy(Qt::CustomContextMenu);
        rightEditor_->setContextMenuPolicy(Qt::CustomContextMenu);

        saveAction_ = new QAction(this);
        saveAction_->setShortcut(QKeySequence::Save);
        saveAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        addAction(saveAction_);

        undoAction_ = new QAction(::openbc::i18n::t("text.undo"), this);
        undoAction_->setShortcut(QKeySequence::Undo);
        undoAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        redoAction_ = new QAction(::openbc::i18n::t("text.redo"), this);
        redoAction_->setShortcut(QKeySequence::Redo);
        redoAction_->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        addAction(undoAction_);
        addAction(redoAction_);

        auto* increaseFontAction = new QAction(this);
        increaseFontAction->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Plus),
                                          QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Equal)});
        increaseFontAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(increaseFontAction, &QAction::triggered, this, [this]() { adjustFontSize(1); });
        addAction(increaseFontAction);

        auto* decreaseFontAction = new QAction(this);
        decreaseFontAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
        decreaseFontAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(decreaseFontAction, &QAction::triggered, this, [this]() { adjustFontSize(-1); });
        addAction(decreaseFontAction);
    }

    void connectSignals() {
        connect(leftEditor_->verticalScrollBar(), &QScrollBar::valueChanged, this,
                [this](int value) {
                    if (!syncing_) {
                        syncing_ = true;
                        rightEditor_->verticalScrollBar()->setValue(value);
                        syncing_ = false;
                    }
                    updateMinimapViewport();
                    updateLargeVisibleDiffSelections();
                    updateExtraSelections();
                    rehighlightVisibleBlocks();
                });
        connect(rightEditor_->verticalScrollBar(), &QScrollBar::valueChanged, this,
                [this](int value) {
                    if (!syncing_) {
                        syncing_ = true;
                        leftEditor_->verticalScrollBar()->setValue(value);
                        syncing_ = false;
                    }
                    updateMinimapViewport();
                    updateLargeVisibleDiffSelections();
                    updateExtraSelections();
                    rehighlightVisibleBlocks();
                });
        const auto updateCurrentRow = [this](const QTextCursor& cursor) {
            currentRow_ = cursor.blockNumber();
            miniMap_->setCurrentRow(currentRow_);
            if (currentRow_ >= 0 && currentRow_ < rows_.size()) {
                preview_->setRow(rows_[currentRow_],
                                 currentRow_ < leftInline_.size() ? leftInline_[currentRow_]
                                                                  : QVector<CharSegment>(),
                                 currentRow_ < rightInline_.size() ? rightInline_[currentRow_]
                                                                   : QVector<CharSegment>(),
                                 currentRow_);
            }
            updateExtraSelections();
        };
        connect(leftEditor_, &QPlainTextEdit::cursorPositionChanged, this,
                [this, updateCurrentRow]() { updateCurrentRow(leftEditor_->textCursor()); });
        connect(rightEditor_, &QPlainTextEdit::cursorPositionChanged, this,
                [this, updateCurrentRow]() { updateCurrentRow(rightEditor_->textCursor()); });
        miniMap_->onRowClicked = [this](int row) { jumpToRow(row); };
        leftEditor_->onArrowClicked = [this](int start, int end) {
            if (!classFileCompare_) copyGroup(start, end, true);
        };
        rightEditor_->onArrowClicked = [this](int start, int end) {
            if (!classFileCompare_) copyGroup(start, end, false);
        };

        connect(findAction_, &QAction::triggered, this,
                [this]() { findBar_->openFor(focusedEditor()); });
        connect(pixelMinimapAction_, &QAction::toggled, this,
                [this](bool on) { miniMap_->setPixelLineMode(on); });

        // Menu / toolbar triggers route to the focused pane's history.
        connect(undoAction_, &QAction::triggered, this, [this]() { undoFocusedSide(); });
        connect(redoAction_, &QAction::triggered, this, [this]() { redoFocusedSide(); });

        // One debounce timer per side: typing in the left pane only ever
        // pushes onto the left history, and vice versa.
        leftEditTimer_ = new QTimer(this);
        leftEditTimer_->setSingleShot(true);
        leftEditTimer_->setInterval(400);
        connect(leftEditTimer_, &QTimer::timeout, this, [this]() {
            syncFromEditors();
            refreshSideHeader(true);
            pushSideHistory(/*left=*/true);
        });
        rightEditTimer_ = new QTimer(this);
        rightEditTimer_->setSingleShot(true);
        rightEditTimer_->setInterval(400);
        connect(rightEditTimer_, &QTimer::timeout, this, [this]() {
            syncFromEditors();
            refreshSideHeader(false);
            pushSideHistory(/*left=*/false);
        });
        connect(leftEditor_->document(), &QTextDocument::contentsChanged, this, [this]() {
            if (applyingProgrammaticUpdate_ || restoringHistory_ || leftHighlighter_->isHighlighting()) return;
            leftUnsaved_ = true;
            refreshSideHeader(true, /*recomputeSize=*/false);
            if (leftEditTimer_) leftEditTimer_->start();
        });
        connect(rightEditor_->document(), &QTextDocument::contentsChanged, this, [this]() {
            if (applyingProgrammaticUpdate_ || restoringHistory_ || rightHighlighter_->isHighlighting()) return;
            rightUnsaved_ = true;
            refreshSideHeader(false, /*recomputeSize=*/false);
            if (rightEditTimer_) rightEditTimer_->start();
        });

        connect(qApp, &QApplication::focusChanged, this, [this](QWidget* old, QWidget* now) {
            if (now == leftEditor_ || now == leftEditor_->viewport()) {
                lastFocusedEditor_ = leftEditor_;
                findBar_->notifyFocused(leftEditor_);
            } else if (now == rightEditor_ || now == rightEditor_->viewport()) {
                lastFocusedEditor_ = rightEditor_;
                findBar_->notifyFocused(rightEditor_);
            }
            // Undo/redo enable-state depends on which pane is focused.
            updateUndoRedoActions();

            const bool leftBlurred = (old == leftEditor_ || old == leftEditor_->viewport()) &&
                                      now != leftEditor_ && now != leftEditor_->viewport();
            const bool rightBlurred = (old == rightEditor_ || old == rightEditor_->viewport()) &&
                                       now != rightEditor_ && now != rightEditor_->viewport();
            if ((leftBlurred && leftEditor_->document()->isModified()) ||
                (rightBlurred && rightEditor_->document()->isModified())) {
                scheduleAutoReload();
            }
        });

        connect(leftEditor_->document(), &QTextDocument::blockCountChanged, this,
                [this](int count) {
                    if (applyingProgrammaticUpdate_ || count == rows_.size()) return;
                    leftStructurallyEdited_ = true;
                    leftEditor_->setDiffData({}, {});
                    scheduleAutoReload();
                });
        connect(rightEditor_->document(), &QTextDocument::blockCountChanged, this,
                [this](int count) {
                    if (applyingProgrammaticUpdate_ || count == rows_.size()) return;
                    rightStructurallyEdited_ = true;
                    rightEditor_->setDiffData({}, {});
                    scheduleAutoReload();
                });

        connect(homeAction_, &QAction::triggered, this,
                [this]() { if (onHomeRequested) onHomeRequested(); });
        connect(sessionsAction_, &QAction::triggered, this,
                [this]() { if (onSessionsRequested) onSessionsRequested(); });
        connect(showAllAction_, &QAction::triggered, this, [this]() { rebuild(); });
        connect(showDiffsAction_, &QAction::triggered, this, [this]() { rebuild(); });
        connect(contextAction_, &QAction::triggered, this, [this]() { rebuild(); });
        connect(syntaxAutoAction_, &QAction::triggered, this, [this]() {
            applyingProgrammaticUpdate_ = true;
            leftHighlighter_->setEnabled(true);
            rightHighlighter_->setEnabled(true);
            applyingProgrammaticUpdate_ = false;
            rehighlightVisibleBlocks();
        });
        connect(syntaxPlainAction_, &QAction::triggered, this, [this]() {
            applyingProgrammaticUpdate_ = true;
            leftHighlighter_->setEnabled(false);
            rightHighlighter_->setEnabled(false);
            applyingProgrammaticUpdate_ = false;
            rehighlightVisibleBlocks();
        });
        connect(vibrantStyleAction_, &QAction::triggered, this, [this]() {
            setHighlightStyle(SyntaxHighlighter::Style::Vibrant);
        });
        connect(classicStyleAction_, &QAction::triggered, this, [this]() {
            setHighlightStyle(SyntaxHighlighter::Style::Classic);
        });
        connect(contrastStyleAction_, &QAction::triggered, this, [this]() {
            setHighlightStyle(SyntaxHighlighter::Style::HighContrast);
        });
        connect(vscodeDarkStyleAction_, &QAction::triggered, this, [this]() {
            setHighlightStyle(SyntaxHighlighter::Style::VsCodeDark);
        });
        connect(minorAction_, &QAction::toggled, this, [this](bool) { rebuild(); });
        connect(rulesAction_, &QAction::toggled, this, [this](bool checked) {
            ruleBar_->setVisible(checked);
            if (checked) ruleEdit_->setFocus();
            beginAsyncRebuild();
        });
        connect(ruleEdit_, &QLineEdit::textChanged, this, [this](const QString& text) {
            ignoreSample_ = text;
            if (rulesAction_->isChecked()) {
                if (ruleEditTimer_) ruleEditTimer_->start();
            }
        });
        connect(ruleClose_, &QToolButton::clicked, this, [this]() {
            rulesAction_->setChecked(false);
        });
        ruleEditTimer_ = new QTimer(this);
        ruleEditTimer_->setSingleShot(true);
        ruleEditTimer_->setInterval(250);
        connect(ruleEditTimer_, &QTimer::timeout, this, [this]() {
            if (rulesAction_->isChecked()) beginAsyncRebuild();
        });
        connect(formatAction_, &QAction::toggled, this, [this](bool checked) {
            const auto mode = checked ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap;
            leftEditor_->setLineWrapMode(mode);
            rightEditor_->setLineWrapMode(mode);
            const bool wasApplyingProgrammaticUpdate = applyingProgrammaticUpdate_;
            applyingProgrammaticUpdate_ = true;
            if (checked) clearJavaDiffRowHeights();
            else synchronizeJavaDiffRowHeights();
            applyingProgrammaticUpdate_ = wasApplyingProgrammaticUpdate;
        });
        connect(copyAction_, &QAction::triggered, this, [this]() {
            const bool fromLeft = !rightEditor_->hasFocus();
            const int row = (fromLeft ? leftEditor_ : rightEditor_)->textCursor().blockNumber();
            const DiffGroup* group = groupContainingRow(row);
            if (group) copyGroup(group->start, group->end, fromLeft);
        });
        connect(nextSectionAction_, &QAction::triggered, this, [this]() { jumpToSection(1); });
        connect(prevSectionAction_, &QAction::triggered, this, [this]() { jumpToSection(-1); });
        connect(swapAction_, &QAction::triggered, this, [this]() {
            flushPendingEdits();
            syncFromEditors();
            std::swap(leftOriginal_, rightOriginal_);
            std::swap(leftPath_, rightPath_);
            std::swap(leftDirtyLines_, rightDirtyLines_);
            std::swap(leftUnsaved_, rightUnsaved_);                      // <-- new
            for (ManualAlignment& alignment : manualAlignments_) {
                std::swap(alignment.leftNumber, alignment.rightNumber);
            }
            std::sort(manualAlignments_.begin(), manualAlignments_.end(),
                      [](const ManualAlignment& first, const ManualAlignment& second) {
                          return first.leftNumber < second.leftNumber;
                      });
            refreshSideHeader(true);
            refreshSideHeader(false);
            applyLanguageHighlighting();
            if (onTitleChanged) onTitleChanged();
            rebuild();
            // Post-swap state goes into *both* histories, so undoing either
            // side restores that side's pre-swap content.
            pushSideHistory(true);
            pushSideHistory(false);
        });
        connect(reloadAction_, &QAction::triggered, this, [this]() {
            syncFromEditors();
            rebuild();
        });

        connect(leftEditor_, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& pos) { showEditorContextMenu(leftEditor_, pos, true); });
        connect(rightEditor_, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& pos) { showEditorContextMenu(rightEditor_, pos, false); });
        connect(saveAction_, &QAction::triggered, this, [this]() { saveFocusedSide(); });

        // Everything the strip does targets the row it SHOWS (contextRow), not whichever row the
        // editors' carets happen to be on by the time the edit commits.
        preview_->onCopyLeftToRight = [this]() {
            const int row = preview_->contextRow();
            if (row < 0 || row >= rows_.size()) return;
            const QString text = rows_[row].left;  // copy: the edit rebuilds rows_
            applyPreviewEdit(false, text, row);
        };
        preview_->onCopyRightToLeft = [this]() {
            const int row = preview_->contextRow();
            if (row < 0 || row >= rows_.size()) return;
            const QString text = rows_[row].right;
            applyPreviewEdit(true, text, row);
        };
        preview_->onLeftEdited = [this](const QString& text) { applyPreviewEdit(true, text, preview_->contextRow()); };
        preview_->onRightEdited = [this](const QString& text) { applyPreviewEdit(false, text, preview_->contextRow()); };
    }

    static QTextCursor cursorAtRow(QPlainTextEdit* editor, int row) {
        return QTextCursor(editor->document()->findBlockByNumber(row));
    }

    void jumpToRow(int row) {
        leftEditor_->setTextCursor(cursorAtRow(leftEditor_, row));
        rightEditor_->setTextCursor(cursorAtRow(rightEditor_, row));
        leftEditor_->ensureCursorVisible();
        rightEditor_->ensureCursorVisible();
        updateMinimapViewport();
    }

    void jumpToSection(int direction) {
        if (groups_.isEmpty()) return;
        const int cursorRow = leftEditor_->textCursor().blockNumber();
        if (direction > 0) {
            for (const auto& group : groups_) {
                if (group.start > cursorRow) {
                    jumpToRow(group.start);
                    return;
                }
            }
        } else {
            for (auto it = groups_.crbegin(); it != groups_.crend(); ++it) {
                if (it->start < cursorRow) {
                    jumpToRow(it->start);
                    return;
                }
            }
        }
    }

    const DiffGroup* groupContainingRow(int row) const {
        for (const auto& group : groups_) {
            if (row >= group.start && row <= group.end) return &group;
        }
        return nullptr;
    }

    void showEditorContextMenu(LineNumberEditor* editor, const QPoint& pos, bool isLeft) {
        const QPoint viewportPos = editor->viewport()->mapFrom(editor, pos);
        const int row = editor->cursorForPosition(viewportPos).blockNumber();
        const DiffGroup* group = groupContainingRow(row);

        QMenu menu(this);
        QAction* alignManually = menu.addAction(::openbc::i18n::t("text.align_manually"));
        QAction* isolate = menu.addAction(::openbc::i18n::t("text.isolate"));
        QAction* copyToOther = menu.addAction(isLeft ? ::openbc::i18n::t("text.copy_to_right") : ::openbc::i18n::t("text.copy_to_left"));
        copyToOther->setEnabled(!classFileCompare_ && group != nullptr);
        menu.addSeparator();
        QAction* editLine = menu.addAction(::openbc::i18n::t("text.edit_line"));
        QAction* insertBlank = menu.addAction(::openbc::i18n::t("text.insert_blank_line"));
        QAction* increaseIndent = menu.addAction(::openbc::i18n::t("text.increase_indent"));
        QAction* decreaseIndent = menu.addAction(::openbc::i18n::t("text.decrease_indent"));
        for (QAction* action : {editLine, insertBlank, increaseIndent, decreaseIndent})
            action->setEnabled(!classFileCompare_);
        menu.addSeparator();
        QAction* compareClipboard = menu.addAction(::openbc::i18n::t("text.compare_to_clipboard"));
        menu.addSeparator();
        QAction* cutAction = menu.addAction(::openbc::i18n::t("text.cut"));
        QAction* copyAction = menu.addAction(::openbc::i18n::t("common.copy"));
        QAction* pasteAction = menu.addAction(::openbc::i18n::t("text.paste"));
        QAction* deleteAction = menu.addAction(::openbc::i18n::t("common.delete"));
        const bool hasSelection = editor->textCursor().hasSelection();
        cutAction->setEnabled(!classFileCompare_ && hasSelection);
        copyAction->setEnabled(hasSelection);
        deleteAction->setEnabled(!classFileCompare_ && hasSelection);
        pasteAction->setEnabled(!classFileCompare_);
        menu.addSeparator();
        QMenu* openWith = menu.addMenu(::openbc::i18n::t("common.open_with"));
        QAction* openDefault = openWith->addAction(::openbc::i18n::t("common.default_application"));
        QAction* openChoose = openWith->addAction(::openbc::i18n::t("common.choose_program"));

        QAction* chosen = menu.exec(editor->viewport()->mapToGlobal(viewportPos));
        if (!chosen) return;

        // Every branch that modifies the editor pushes the pre-edit state
        // onto *that side's* history before applying, then the post-edit
        // state after - so Ctrl+Z from that pane can always walk back.
        const bool sideIsLeft = (editor == leftEditor_);
        if (chosen == alignManually) {
            beginManualAlignment(sideIsLeft, row);
        } else if (chosen == isolate) {
            status_->setText(::openbc::i18n::t("text.isolate_showing_only_this_difference_section"));
            if (!showDiffsAction_->isChecked() && !contextAction_->isChecked()) {
                showDiffsAction_->setChecked(true);
            } else {
                contextAction_->setChecked(true);
            }
            rebuild();
        } else if (chosen == copyToOther && group) {
            copyGroup(group->start, group->end, isLeft);
        } else if (chosen == editLine) {
            editor->setTextCursor(cursorAtRow(editor, row));
            editor->setFocus();
        } else if (chosen == insertBlank) {
            flushPendingEdits();
            syncFromEditors();
            QTextCursor cursor = cursorAtRow(editor, row);
            cursor.movePosition(QTextCursor::StartOfBlock);
            cursor.insertBlock();
            syncFromEditors();
            pushSideHistory(sideIsLeft);
        } else if (chosen == increaseIndent || chosen == decreaseIndent) {
            flushPendingEdits();
            syncFromEditors();
            indentRow(editor, row, chosen == increaseIndent);
            syncFromEditors();
            pushSideHistory(sideIsLeft);
        } else if (chosen == compareClipboard) {
            compareToClipboard(isLeft);
        } else if (chosen == cutAction) {
            flushPendingEdits();
            syncFromEditors();
            editor->cut();
            syncFromEditors();
            pushSideHistory(sideIsLeft);
        } else if (chosen == copyAction) {
            editor->copy();
        } else if (chosen == pasteAction) {
            flushPendingEdits();
            syncFromEditors();
            editor->paste();
            syncFromEditors();
            pushSideHistory(sideIsLeft);
        } else if (chosen == deleteAction) {
            QTextCursor cursor = editor->textCursor();
            if (cursor.hasSelection()) {
                flushPendingEdits();
                syncFromEditors();
                cursor.removeSelectedText();
                syncFromEditors();
                pushSideHistory(sideIsLeft);
            }
        } else if (chosen == openDefault || chosen == openChoose) {
            const QString path = isLeft ? leftPath_ : rightPath_;
            RemoteProfile profile;
            if (RemoteProfileStore::findProfileForPath(path, &profile)) {
                QMessageBox::information(this, ::openbc::i18n::t("common.open_with"),
                                         ::openbc::i18n::t("text.remote_files_must_be_downloaded_before"));
                return;
            }
            if (archives::isVirtual(path)) {
                QMessageBox::information(this, ::openbc::i18n::t("common.open_with"),
                                         ::openbc::i18n::t("text.files_inside_an_archive_must_be"));
                return;
            }
            if (chosen == openDefault) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            } else {
                const QString program = QFileDialog::getOpenFileName(this, ::openbc::i18n::t("common.choose_application"));
                if (!program.isEmpty()) QProcess::startDetached(program, {path});
            }
        }
    }

    static void indentRow(LineNumberEditor* editor, int row, bool increase) {
        QTextCursor cursor = cursorAtRow(editor, row);
        cursor.movePosition(QTextCursor::StartOfBlock);
        if (increase) {
            cursor.insertText("    ");
            return;
        }
        for (int i = 0; i < 4; ++i) {
            QTextCursor probe = cursorAtRow(editor, row);
            probe.movePosition(QTextCursor::StartOfBlock);
            probe.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor, 1);
            if (probe.selectedText() == " " || probe.selectedText() == "\t") {
                probe.removeSelectedText();
            } else {
                break;
            }
        }
    }

    void compareToClipboard(bool isLeft) {
        const QString clipboard = QApplication::clipboard()->text();
        if (clipboard.isEmpty()) {
            status_->setText(::openbc::i18n::t("text.clipboard_is_empty_nothing_to_compare"));
            return;
        }
        const QStringList clipboardLines = clipboard.split('\n');
        const QStringList& fileLines = isLeft ? leftOriginal_ : rightOriginal_;
        const QVector<TextDiffLine> comparison =
            alignTextLines(fileLines, clipboardLines, QString(), instrumentationSessionId_);
        int differences = 0;
        for (const auto& line : comparison) {
            if (line.changed) ++differences;
        }
        status_->setText(::openbc::i18n::t("text.compare_to_clipboard_differing_line_s", differences, isLeft ? "left" : "right"));
    }

    void syncFromEditors() {
        if (largeFileMode_) return;
        if (!leftStructurallyEdited_) {
            for (int i = 0; i < rows_.size() && i < leftEditor_->document()->blockCount(); ++i) {
                rows_[i].left = leftEditor_->document()->findBlockByNumber(i).text();
            }
            leftOriginal_ = materializeSide(true);
        } else {
            leftOriginal_ = leftEditor_->realLines();
        }
        if (!rightStructurallyEdited_) {
            for (int i = 0; i < rows_.size() && i < rightEditor_->document()->blockCount(); ++i) {
                rows_[i].right = rightEditor_->document()->findBlockByNumber(i).text();
            }
            rightOriginal_ = materializeSide(false);
        } else {
            rightOriginal_ = rightEditor_->realLines();
        }
    }

    QStringList materializeSide(bool left) const {
        QStringList result;
        for (const auto& row : rows_) {
            const int number = left ? row.leftNumber : row.rightNumber;
            const QString& text = left ? row.left : row.right;
            if (number > 0 || !text.isEmpty()) result << text;
        }
        return result;
    }

    // ---------------------------------------------------------------------
    // Per-side undo / redo history.
    //
    // rebuild() replaces both editors' text via setPlainText(), which wipes
    // the per-document undo stacks. Instead of one both-sides history, each
    // pane now owns its own stack: any operation that changes a side pushes
    // that side's new state onto its history, and Ctrl+Z / Ctrl+Y walk only
    // the *focused* pane's stack. Undoing the left pane therefore never
    // touches the right pane's content or its own undo position.
    //
    // Each push captures the *current* state, so the history is a list of
    // historical versions of one side, with `*HistoryIndex_` pointing at the
    // version currently displayed. Entries survive saves (a save only writes
    // to disk) and only die when the tab is closed, bounded to
    // kMaxHistoryEntries snapshots per side.
    // ---------------------------------------------------------------------
    struct SideSnapshot {
        QStringList lines;
        QSet<int> dirty;
        QString path;
        bool unsaved = false;   // <-- new
    };
    static constexpr int kMaxHistoryEntries = 200;

    // Appends a snapshot of one side to that side's history. No-op if the
    // side's current state already matches the snapshot at the current
    // index (which happens routinely for the unchanged side in operations
    // that push both sides).
    void pushSideHistory(bool left) {
        if (restoringHistory_) return;
        QVector<SideSnapshot>& history = left ? leftHistory_ : rightHistory_;
        int& index = left ? leftHistoryIndex_ : rightHistoryIndex_;
        SideSnapshot snap;
        if (left) {
            snap.lines = leftOriginal_;
            snap.dirty = leftDirtyLines_;
            snap.path = leftPath_;
            snap.unsaved = leftUnsaved_;       // <-- new
        } else {
            snap.lines = rightOriginal_;
            snap.dirty = rightDirtyLines_;
            snap.path = rightPath_;
            snap.unsaved = rightUnsaved_;      // <-- new
        }
        if (index >= 0 && index < history.size()) {
            const SideSnapshot& cur = history[index];
            if (cur.lines == snap.lines && cur.dirty == snap.dirty &&
                cur.path == snap.path && cur.unsaved == snap.unsaved) {   // <-- new
                updateUndoRedoActions();
                return;
            }
        }
        if (index >= 0 && index + 1 < history.size()) {
            history.resize(index + 1);
        }
        history.append(std::move(snap));
        if (history.size() > kMaxHistoryEntries) history.removeFirst();
        index = history.size() - 1;
        updateUndoRedoActions();
    }

    // Flushes any debounced typing on *both* sides into their respective
    // histories, so hitting Ctrl+Z immediately after typing (or starting a
    // copy / load / swap) still has the pre-edit state as its own entry.
    void flushPendingEdits() {
        bool leftDirty = false;
        bool rightDirty = false;
        if (leftEditTimer_ && leftEditTimer_->isActive()) {
            leftEditTimer_->stop();
            leftDirty = true;
        }
        if (rightEditTimer_ && rightEditTimer_->isActive()) {
            rightEditTimer_->stop();
            rightDirty = true;
        }
        if (!leftDirty && !rightDirty) return;
        syncFromEditors();
        if (leftDirty) pushSideHistory(true);
        if (rightDirty) pushSideHistory(false);
    }

    void undoFocusedSide() {
        if (classFileCompare_ || largeFileMode_) return;
        flushPendingEdits();
        LineNumberEditor* editor = focusedEditor();
        const bool left = (editor == leftEditor_);
        QVector<SideSnapshot>& history = left ? leftHistory_ : rightHistory_;
        int& index = left ? leftHistoryIndex_ : rightHistoryIndex_;
        if (index <= 0) return;
        --index;
        applySideSnapshot(left);
        status_->setText(::openbc::i18n::t("text.undo_2", left ? "left" : "right", index + 1, history.size()));
    }

    void redoFocusedSide() {
        if (classFileCompare_ || largeFileMode_) return;
        flushPendingEdits();
        LineNumberEditor* editor = focusedEditor();
        const bool left = (editor == leftEditor_);
        QVector<SideSnapshot>& history = left ? leftHistory_ : rightHistory_;
        int& index = left ? leftHistoryIndex_ : rightHistoryIndex_;
        if (index < 0 || index >= history.size() - 1) return;
        ++index;
        applySideSnapshot(left);
        status_->setText(::openbc::i18n::t("text.redo_2", left ? "left" : "right", index + 1, history.size()));
    }

    // Restores one side from its current history entry and rebuilds the
    // whole view (so the diff colouring, minimap, arrow gutters, dirty
    // indicators and side headers are all recomputed). The *other* side is
    // left completely untouched.
    void applySideSnapshot(bool left) {
        QVector<SideSnapshot>& history = left ? leftHistory_ : rightHistory_;
        const int index = left ? leftHistoryIndex_ : rightHistoryIndex_;
        if (index < 0 || index >= history.size()) return;
        restoringHistory_ = true;
        const SideSnapshot& snap = history[index];
        bool pathChanged = false;
        if (left) {
            leftOriginal_ = snap.lines;
            leftDirtyLines_ = snap.dirty;
            leftUnsaved_ = snap.unsaved;       // <-- new
            pathChanged = (leftPath_ != snap.path);
            leftPath_ = snap.path;
            leftStructurallyEdited_ = false;
        } else {
            rightOriginal_ = snap.lines;
            rightDirtyLines_ = snap.dirty;
            rightUnsaved_ = snap.unsaved;     // <-- new
            pathChanged = (rightPath_ != snap.path);
            rightPath_ = snap.path;
            rightStructurallyEdited_ = false;
        }
        if (pathChanged) applyLanguageHighlighting();
        rebuild();
        restoringHistory_ = false;
        if (pathChanged && onTitleChanged) onTitleChanged();
        updateUndoRedoActions();
    }

    // Enabled-state of the Edit-menu Undo/Redo entries follows whichever
    // pane currently has focus.
    void updateUndoRedoActions() {
        if (classFileCompare_ || largeFileMode_) {
            if (undoAction_) undoAction_->setEnabled(false);
            if (redoAction_) redoAction_->setEnabled(false);
            return;
        }
        LineNumberEditor* editor = focusedEditor();
        const bool left = (editor == leftEditor_);
        const int index = left ? leftHistoryIndex_ : rightHistoryIndex_;
        const int size = left ? leftHistory_.size() : rightHistory_.size();
        if (undoAction_) undoAction_->setEnabled(index > 0);
        if (redoAction_) redoAction_->setEnabled(index >= 0 && index < size - 1);
    }

    void copyGroup(int startRow, int endRow, bool leftToRight) {
        if (classFileCompare_ || largeFileMode_) return;
        flushPendingEdits();
        syncFromEditors();
        startRow = qMax(0, startRow);
        endRow = qMin(rows_.size() - 1, endRow);
        if (startRow > endRow) return;
        int shift = 0;
        for (int row = startRow; row <= endRow; ++row) {
            const TextDiffLine& copied = rows_[row];
            if (leftToRight) {
                if (copied.leftNumber == 0) continue;
                if (copied.rightNumber > 0) {
                    const int lineNumber = copied.rightNumber + shift;
                    rightOriginal_[lineNumber - 1] = copied.left;
                    rightDirtyLines_.insert(lineNumber);
                } else {
                    const int insertAt = insertionIndex(row, /*forRight=*/true) + shift;
                    rightOriginal_.insert(insertAt, copied.left);
                    markDirtyForInsert(rightDirtyLines_, insertAt + 1);
                    ++shift;
                }
            } else {
                if (copied.rightNumber == 0) continue;
                if (copied.leftNumber > 0) {
                    const int lineNumber = copied.leftNumber + shift;
                    leftOriginal_[lineNumber - 1] = copied.right;
                    leftDirtyLines_.insert(lineNumber);
                } else {
                    const int insertAt = insertionIndex(row, /*forRight=*/false) + shift;
                    leftOriginal_.insert(insertAt, copied.right);
                    markDirtyForInsert(leftDirtyLines_, insertAt + 1);
                    ++shift;
                }
            }
        }
        // Mark the destination side unsaved *before* rebuild() so its
        // refreshSideHeader() picks up the new flag and recolours the icon.
        if (leftToRight) rightUnsaved_ = true;
        else              leftUnsaved_ = true;
        rebuild();
        pushSideHistory(/*left=*/!leftToRight);
    }

    static void markDirtyForInsert(QSet<int>& dirty, int insertedAt1Based) {
        QSet<int> shifted;
        for (int number : dirty) {
            shifted.insert(number >= insertedAt1Based ? number + 1 : number);
        }
        shifted.insert(insertedAt1Based);
        dirty = shifted;
    }

    int insertionIndex(int fromRow, bool forRight) const {
        for (int i = fromRow - 1; i >= 0; --i) {
            const int number = forRight ? rows_[i].rightNumber : rows_[i].leftNumber;
            if (number > 0) return number;
        }
        return 0;
    }

    QVector<TextDiffLine> visibleRows(const QVector<TextDiffLine>& all) const {
        if (showAllAction_->isChecked()) {
            return all;
        }
        QVector<bool> keep(all.size(), false);
        const int context = contextAction_->isChecked() ? 2 : 0;
        for (int i = 0; i < all.size(); ++i) {
            if (!all[i].changed) continue;
            for (int j = qMax(0, i - context); j <= qMin(all.size() - 1, i + context); ++j) {
                keep[j] = true;
            }
        }
        QVector<TextDiffLine> result;
        for (int i = 0; i < all.size(); ++i) {
            if (keep[i]) result.push_back(all[i]);
        }
        return result;
    }

    bool shouldSynchronizeJavaDiffRowHeights() const {
        return classFileCompare_ && decompileJavaAction_ && decompileJavaAction_->isChecked() &&
               formatAction_ && !formatAction_->isChecked();
    }

    void clearJavaDiffRowHeights() {
        if (!classFileCompare_) return;
        const auto clear = [](LineNumberEditor* editor) {
            QTextCursor cursor(editor->document());
            cursor.beginEditBlock();
            for (QTextBlock block = editor->document()->begin(); block.isValid();
                 block = block.next()) {
                QTextBlockFormat format = block.blockFormat();
                if (!format.hasProperty(QTextFormat::LineHeight)) continue;
                format.clearProperty(QTextFormat::LineHeight);
                cursor.setPosition(block.position());
                cursor.setBlockFormat(format);
            }
            cursor.endEditBlock();
        };
        clear(leftEditor_);
        clear(rightEditor_);
    }

    void synchronizeJavaDiffRowHeights() {
        if (!shouldSynchronizeJavaDiffRowHeights()) return;
        const int rowCount = qMin(rows_.size(),
                                  qMin(leftEditor_->document()->blockCount(),
                                       rightEditor_->document()->blockCount()));
        QVector<qreal> sharedHeights;
        sharedHeights.reserve(rowCount);
        for (int row = 0; row < rowCount; ++row) {
            const QTextBlock leftBlock = leftEditor_->document()->findBlockByNumber(row);
            const QTextBlock rightBlock = rightEditor_->document()->findBlockByNumber(row);
            const QTextLayout* leftLayout = leftBlock.layout();
            const QTextLayout* rightLayout = rightBlock.layout();
            const qreal leftHeight = leftLayout && leftLayout->lineCount() > 0
                                         ? leftLayout->lineAt(0).height()
                                         : 0.0;
            const qreal rightHeight = rightLayout && rightLayout->lineCount() > 0
                                          ? rightLayout->lineAt(0).height()
                                          : 0.0;
            const qreal sharedHeight = qMax(leftHeight, rightHeight);
            sharedHeights.push_back(sharedHeight);
        }

        const auto setHeights = [&sharedHeights](LineNumberEditor* editor) {
            QTextCursor cursor(editor->document());
            cursor.beginEditBlock();
            for (int row = 0; row < sharedHeights.size(); ++row) {
                if (sharedHeights[row] <= 0.0) continue;
                const QTextBlock block = editor->document()->findBlockByNumber(row);
                QTextBlockFormat format = block.blockFormat();
                format.setLineHeight(sharedHeights[row], QTextBlockFormat::FixedHeight);
                cursor.setPosition(block.position());
                cursor.setBlockFormat(format);
            }
            cursor.endEditBlock();
        };
        setHeights(leftEditor_);
        setHeights(rightEditor_);
    }

    struct CursorSnapshot {
        int block = 0;
        int column = 0;
        int scroll = 0;
    };

    static CursorSnapshot captureCursor(LineNumberEditor* editor) {
        const QTextCursor cursor = editor->textCursor();
        return {cursor.blockNumber(), cursor.positionInBlock(), editor->verticalScrollBar()->value()};
    }

    static void restoreCursor(LineNumberEditor* editor, const CursorSnapshot& snap) {
        const QTextBlock block =
            editor->document()->findBlockByNumber(qBound(0, snap.block, editor->document()->blockCount() - 1));
        QTextCursor cursor(block);
        cursor.setPosition(block.position() + qBound(0, snap.column, qMax(0, block.length() - 1)));
        editor->setTextCursor(cursor);
        editor->verticalScrollBar()->setValue(qMin(snap.scroll, editor->verticalScrollBar()->maximum()));
    }

    void scheduleAutoReload() {
        if (autoReloadPending_) return;
        autoReloadPending_ = true;
        QTimer::singleShot(0, this, [this]() {
            autoReloadPending_ = false;
            syncFromEditors();
            rebuild();
            // Only the side that was actually edited will get a real push;
            // the other side dedups against its current head.
            pushSideHistory(true);
            pushSideHistory(false);
        });
    }

    QString activeIgnoreSample() const {
        return rulesAction_ && rulesAction_->isChecked() ? ignoreSample_ : QString();
    }

    QVector<TextDiffLine> alignWithManualOverrides() const {
        QVector<TextDiffLine> result;
        int leftStart = 0;
        int rightStart = 0;
        const auto appendAutomatic = [&](int leftEnd, int rightEnd) {
            if (leftStart >= leftEnd && rightStart >= rightEnd) return;
            const QStringList leftPart = leftOriginal_.mid(leftStart, leftEnd - leftStart);
            const QStringList rightPart = rightOriginal_.mid(rightStart, rightEnd - rightStart);
            QVector<TextDiffLine> segment =
                alignTextLines(leftPart, rightPart, activeIgnoreSample(), instrumentationSessionId_);
            for (TextDiffLine& row : segment) {
                if (row.leftNumber > 0) row.leftNumber += leftStart;
                if (row.rightNumber > 0) row.rightNumber += rightStart;
                result.push_back(row);
            }
        };

        for (const ManualAlignment& alignment : manualAlignments_) {
            if (alignment.leftNumber <= leftStart || alignment.rightNumber <= rightStart ||
                alignment.leftNumber > leftOriginal_.size() ||
                alignment.rightNumber > rightOriginal_.size()) {
                continue;
            }
            appendAutomatic(alignment.leftNumber - 1, alignment.rightNumber - 1);
            const QString& leftLine = leftOriginal_[alignment.leftNumber - 1];
            const QString& rightLine = rightOriginal_[alignment.rightNumber - 1];
            result.push_back({leftLine,
                              rightLine,
                              alignment.leftNumber,
                              alignment.rightNumber,
                              leftLine != rightLine,
                              normalizedTextLine(leftLine) == normalizedTextLine(rightLine)});
            leftStart = alignment.leftNumber;
            rightStart = alignment.rightNumber;
        }
        appendAutomatic(leftOriginal_.size(), rightOriginal_.size());
        return result;
    }

    void rebuild() {
        if (largeFileMode_) {
            status_->setText(::openbc::i18n::t("text.large_file_blocks_are_matched_once"));
            return;
        }
        const CursorSnapshot leftSnap = captureCursor(leftEditor_);
        const CursorSnapshot rightSnap = captureCursor(rightEditor_);

        QVector<TextDiffLine> all = alignWithManualOverrides();
        if (minorAction_->isChecked()) {
            for (auto& row : all) {
                if (row.whitespaceOnly) row.changed = false;
            }
        }
        rows_ = visibleRows(all);
        groups_ = groupDiffRows(rows_);
        computeInlineDiffs(rows_);

        QStringList leftLines;
        QStringList rightLines;
        QVector<int> leftNumbers;
        QVector<int> rightNumbers;
        int differenceCount = 0;
        int sectionCount = 0;
        bool inSection = false;
        for (const auto& row : rows_) {
            leftLines << row.left;
            rightLines << row.right;
            leftNumbers << row.leftNumber;
            rightNumbers << row.rightNumber;
            if (row.changed) {
                ++differenceCount;
                if (!inSection) ++sectionCount;
                inSection = true;
            } else {
                inSection = false;
            }
        }

        applyingProgrammaticUpdate_ = true;
        setEditorText(leftEditor_, leftLines.join('\n'));
        setEditorText(rightEditor_, rightLines.join('\n'));
        leftStructurallyEdited_ = false;
        rightStructurallyEdited_ = false;
        leftEditor_->document()->setModified(false);
        rightEditor_->document()->setModified(false);
        currentRow_ = -1;
        preview_->clear();
        restoreCursors(leftSnap, rightSnap);

        leftEditor_->setLineNumbers(leftNumbers);
        rightEditor_->setLineNumbers(rightNumbers);
        registerFillerRows();
        leftEditor_->setDiffData(rows_, groups_);
        rightEditor_->setDiffData(rows_, groups_);
        leftEditor_->setInlineDiffs(leftInline_);
        rightEditor_->setInlineDiffs(rightInline_);
        leftHighlighter_->refreshInlineDiffs();
        rightHighlighter_->refreshInlineDiffs();
        synchronizeJavaDiffRowHeights();
        applyingProgrammaticUpdate_ = false;
        computeDiffSelections(rows_);
        miniMap_->setRows(rows_);
        miniMap_->setCurrentRow(currentRow_);
        refreshDirtyIndicators();
        updateMinimapViewport();
        refreshSideHeader(true);
        refreshSideHeader(false);
        status_->setText(compare_status::summaryText(sectionCount, rows_.size(), differenceCount));
        if (diffNavigator_) diffNavigator_->setEnabled(sectionCount > 0);
    }

    void appendDiffSelections(const QVector<TextDiffLine>& rows, int rowOffset) {
        const auto addSelection = [this](LineNumberEditor* editor, int row, const QBrush& brush) {
            QTextEdit::ExtraSelection selection;
            selection.format.setBackground(brush);
            selection.format.setProperty(QTextFormat::FullWidthSelection, true);
            selection.cursor = cursorAtRow(editor, row);
            (editor == leftEditor_ ? leftDiffSelections_ : rightDiffSelections_).append(selection);
        };
        static const QBrush kHatch(QColor(0x50, 0x50, 0x50, 130), Qt::BDiagPattern);
        // Tools > Options > Appearance > File Views > Compare colors (overrides keep the default alpha
        // unless the user picked a translucent colour).
        namespace ap = openbc::ui::appearance;
        const QColor differentBg = ap::background("File Views/Different", QColor(150, 120, 30, 150));
        const QColor unimportantBg = ap::background("File Views/Unimportant", QColor(45, 90, 135, 150));
        const QColor leftOnlyBg = ap::background("File Views/Left only", QColor(70, 70, 70, 90));
        const QColor rightOnlyBg = ap::background("File Views/Right only", QColor(70, 70, 70, 90));
        for (int row = 0; row < rows.size(); ++row) {
            const TextDiffLine& line = rows[row];
            if (!line.changed) continue;
            const int documentRow = row + rowOffset;
            if (line.whitespaceOnly) {
                addSelection(leftEditor_, documentRow, unimportantBg);
                addSelection(rightEditor_, documentRow, unimportantBg);
            } else if (line.leftNumber > 0 && line.rightNumber > 0) {
                addSelection(leftEditor_, documentRow, differentBg);
                addSelection(rightEditor_, documentRow, differentBg);
            } else if (line.leftNumber > 0) {
                addSelection(leftEditor_, documentRow, leftOnlyBg);
                addSelection(rightEditor_, documentRow, kHatch);
            } else if (line.rightNumber > 0) {
                addSelection(rightEditor_, documentRow, rightOnlyBg);
                addSelection(leftEditor_, documentRow, kHatch);
            }
        }
    }

    void computeDiffSelections(const QVector<TextDiffLine>& rows) {
        leftDiffSelections_.clear();
        rightDiffSelections_.clear();
        appendDiffSelections(rows, 0);
    }

    void updateLargeVisibleDiffSelections() {
        if (!largeFileMode_) return;
        leftDiffSelections_.clear();
        rightDiffSelections_.clear();
        if (rows_.isEmpty()) return;
        const auto visibleRange = [](LineNumberEditor* editor) {
            const int first = editor->cursorForPosition(QPoint(2, 2)).blockNumber();
            const int last = editor->cursorForPosition(
                QPoint(2, qMax(2, editor->viewport()->height() - 2))).blockNumber();
            return qMakePair(first, qMax(first, last));
        };
        const auto leftRange = visibleRange(leftEditor_);
        const auto rightRange = visibleRange(rightEditor_);
        const int lastRow = rows_.size() - 1;
        const int first = qBound(0, qMin(leftRange.first, rightRange.first), lastRow);
        const int last = qBound(first, qMax(leftRange.second, rightRange.second), lastRow);
        if (first <= last) appendDiffSelections(rows_.mid(first, last - first + 1), first);
    }

    void rehighlightVisibleBlocks() {
        if (!largeFileMode_ || leftHighlighter_->isHighlighting() ||
            rightHighlighter_->isHighlighting()) return;
        const auto visibleRange = [](LineNumberEditor* editor) {
            const int first = editor->cursorForPosition(QPoint(2, 2)).blockNumber();
            const int last = editor->cursorForPosition(
                QPoint(2, qMax(2, editor->viewport()->height() - 2))).blockNumber();
            return qMakePair(first, qMax(first, last));
        };
        const auto leftRange = visibleRange(leftEditor_);
        const auto rightRange = visibleRange(rightEditor_);
        leftHighlighter_->rehighlightVisibleBlocks(leftRange.first, leftRange.second);
        rightHighlighter_->rehighlightVisibleBlocks(rightRange.first, rightRange.second);
    }

    QSet<int> dirtyRowIndices(bool left) const {
        const QSet<int>& dirty = left ? leftDirtyLines_ : rightDirtyLines_;
        QSet<int> result;
        if (dirty.isEmpty()) return result;
        for (int row = 0; row < rows_.size(); ++row) {
            const int number = left ? rows_[row].leftNumber : rows_[row].rightNumber;
            if (number > 0 && dirty.contains(number)) result.insert(row);
        }
        return result;
    }

    void refreshDirtyIndicators() {
        leftDirtyRows_ = dirtyRowIndices(true);
        rightDirtyRows_ = dirtyRowIndices(false);
        updateExtraSelections();
        leftEditor_->setDirtyRows(leftDirtyRows_);
        rightEditor_->setDirtyRows(rightDirtyRows_);
        QSet<int> bothDirty = leftDirtyRows_;
        bothDirty.unite(rightDirtyRows_);
        miniMap_->setDirtyRows(bothDirty);
    }

    void updateExtraSelections() {
        const auto withOverlays = [this](LineNumberEditor* editor,
                                         QVector<QTextEdit::ExtraSelection> selections,
                                         const QSet<int>& dirtyRows) {
            static const QColor kDirty(40, 170, 90, 170);
            for (int row : dirtyRows) {
                if (row < 0 || row >= editor->document()->blockCount()) continue;
                QTextEdit::ExtraSelection dirty;
                dirty.format.setBackground(kDirty);
                dirty.format.setProperty(QTextFormat::FullWidthSelection, true);
                dirty.cursor = cursorAtRow(editor, row);
                selections.append(dirty);
            }
            if (currentRow_ >= 0 && currentRow_ < editor->document()->blockCount()) {
                QTextEdit::ExtraSelection current;
                current.format.setBackground(QColor(255, 255, 255, 22));
                current.format.setProperty(QTextFormat::FullWidthSelection, true);
                current.cursor = cursorAtRow(editor, currentRow_);
                selections.append(current);
            }
            return selections;
        };
        leftEditor_->setExtraSelections(withOverlays(leftEditor_, leftDiffSelections_, leftDirtyRows_));
        rightEditor_->setExtraSelections(
            withOverlays(rightEditor_, rightDiffSelections_, rightDirtyRows_));
    }

    void updateMinimapViewport() {
        const QScrollBar* bar = leftEditor_->verticalScrollBar();
        const qreal pageStep = qMax(1, bar->pageStep());
        const qreal total = qMax<qreal>(1.0, bar->maximum() + pageStep);
        const qreal start = static_cast<qreal>(bar->value()) / total;
        const qreal span = pageStep / total;
        miniMap_->setViewport(start, span);
    }

    void saveFocusedSide() {
        if (classFileCompare_ || largeFileMode_) return;
        syncFromEditors();
        if (leftEditor_->hasFocus()) {
            saveSide(true);
        } else if (rightEditor_->hasFocus()) {
            saveSide(false);
        } else {
            status_->setText(::openbc::i18n::t("text.click_into_a_pane_first_then"));
        }
    }

    void loadSide(bool left, const QString& path) {
        if (changes_) changes_->track(left ? 0 : 1, path);  // baseline BEFORE the read below
        const QString candidateLeft = left ? path : leftPath_;
        const QString candidateRight = left ? rightPath_ : path;
        const QFileInfo candidateInfo(path);
        if (!path.isEmpty() && candidateInfo.exists() && candidateInfo.isFile() &&
            static_cast<quint64>(candidateInfo.size()) > kMaxLargeCompareFileBytes) {
            status_->setText(::openbc::i18n::t("text.text_comparisons_support_local_files_up"));
            return;
        }
        const bool useLargeMode =
            shouldUseLargeFileMode(candidateLeft, candidateRight,
                                   left ? QString() : leftRaw_, left ? rightRaw_ : QString());
        if (useLargeMode) {
            largeFileMode_ = true;
            (left ? leftPath_ : rightPath_) = path;
            updateClassFileUi(/*resetDecompileMode=*/false);
            leftHighlighter_->setDeferred(true);
            rightHighlighter_->setDeferred(true);
            leftHighlighter_->setIncremental(true);
            rightHighlighter_->setIncremental(true);
            leftEditor_->setLargeContentMode(true);
            rightEditor_->setLargeContentMode(true);
            largePageIndex_ = -1;
            largeModel_.reset();          // a reloaded side must be re-aligned globally
            largeNextRow_ = 0;
            largeLeftLineCount_ = 0;
            largeRightLineCount_ = 0;
            leftOriginal_.clear();
            rightOriginal_.clear();
            leftRaw_.clear();
            rightRaw_.clear();
            leftDiffSelections_.clear();
            rightDiffSelections_.clear();
            leftEditor_->setDiffData({}, {});
            rightEditor_->setDiffData({}, {});
            leftEditor_->setLineNumbers({});
            rightEditor_->setLineNumbers({});
            leftEditor_->setDirtyRows({});
            rightEditor_->setDirtyRows({});
            leftEditor_->setInlineDiffs({});
            rightEditor_->setInlineDiffs({});
            leftEditor_->clear();
            rightEditor_->clear();
            rows_.clear();
            leftInline_.clear();
            rightInline_.clear();
            leftDirtyLines_.clear();
            rightDirtyLines_.clear();
            currentRow_ = -1;
            miniMap_->setRows({});
            loadLargePage();
            refreshSideHeader(true);
            refreshSideHeader(false);
            if (onTitleChanged) onTitleChanged();
            return;
        }
        if (largeFileMode_) {
            largeFileMode_ = false;
            ++largePageGeneration_;
            leftHighlighter_->setDeferred(true);
            rightHighlighter_->setDeferred(true);
            leftHighlighter_->setIncremental(false);
            rightHighlighter_->setIncremental(false);
            updateClassFileUi(/*resetDecompileMode=*/false);
        }
        const QPointer<TextCompareViewer> view(this);
        progress_->show();
        status_->setText(::openbc::i18n::t("text.loading", QFileInfo(path).fileName()));
        // Resolved on the GUI thread (cheap: an in-memory profile-tree
        // lookup) so the background lambda below only ever needs the
        // profile struct, not RemoteProfileStore itself.
        RemoteProfile remoteProfile;
        const bool isRemote = RemoteProfileStore::findProfileForPath(path, &remoteProfile);
        const bool isVirtual = !isRemote && archives::isVirtual(path);  // inside an archive
        const bool classFile = isJavaClassFilePath(path);
        const bool decompileClass =
            classFile && (!classFileCompare_ ||
                          (decompileJavaAction_ && decompileJavaAction_->isChecked()));
        QThreadPool::globalInstance()->start(
            [view, left, path, isRemote, isVirtual, remoteProfile, classFile, decompileClass]() {
            bool opened = false;
            QString text;
            QString openError;
            const auto convertClass = [&](const QByteArray& bytes) {
                if (!decompileClass) {
                    text = javaClassByteDump(bytes);
                    return true;
                }
                if (decompileJavaClass(bytes, path, &text, &openError)) return true;
                text = QStringLiteral("// Java decompilation failed: ") + openError +
                       QStringLiteral("\n// Showing the class-file bytes:\n") +
                       javaClassByteDump(bytes);
                openError.clear();
                return true;
            };
            if (isRemote) {
                QByteArray bytes;
                opened = sharedVfsBridge().remoteReadFile(
                    remoteProfile, remoteRelativePath(path, remoteProfile), &bytes, &openError);
                if (opened) opened = classFile ? convertClass(bytes) : (text = QString::fromUtf8(bytes), true);
            } else if (isVirtual) {
                QByteArray bytes;
                opened = sharedVfsBridge().localReadFile(path, &bytes, &openError);
                if (opened) opened = classFile ? convertClass(bytes) : (text = QString::fromUtf8(bytes), true);
            } else {
                QFile file(path);
                if (classFile) {
                    opened = file.open(QIODevice::ReadOnly);
                    if (opened) opened = convertClass(file.readAll());
                } else {
                    opened = file.open(QIODevice::ReadOnly | QIODevice::Text);
                    if (opened) text = QTextStream(&file).readAll();
                }
                if (!opened && openError.isEmpty()) openError = file.errorString();
            }
            if (!view) return;
            QMetaObject::invokeMethod(view, [view, left, path, opened, text, openError]() {
                if (!view) return;
                if (!opened) {
                    view->progress_->hide();
                    view->status_->setText((isJavaClassFilePath(path)
                                                ? "Could not decompile or open "
                                                : "Could not open ") + path +
                                            (openError.isEmpty() ? QString() : " (" + openError + ")"));
                    return;
                }
                view->flushPendingEdits();
                view->syncFromEditors();
                (left ? view->leftPath_ : view->rightPath_) = path;
                view->updateClassFileUi(/*resetDecompileMode=*/false);
                (left ? view->leftRaw_ : view->rightRaw_) = text;
                (left ? view->leftDirtyLines_ : view->rightDirtyLines_).clear();
                view->manualAlignments_.clear();
                view->manualAlignmentPending_ = false;
                view->setManualAlignmentCursor(false);
                if (left) view->leftUnsaved_ = false; else view->rightUnsaved_ = false;
                (left ? view->leftStructurallyEdited_ : view->rightStructurallyEdited_) = false;
                view->applyLanguageHighlighting();
                view->showRawText();
                view->beginAsyncRebuild();
                view->refreshSideHeader(true);
                view->refreshSideHeader(false);
                view->refreshDirtyIndicators();
                if (view->onTitleChanged) view->onTitleChanged();
                view->status_->setText(::openbc::i18n::t("text.loaded_comparing", QFileInfo(path).fileName()));
            }, Qt::QueuedConnection);
        });
    }

    bool sideDirty(bool left) const {
        return (left ? leftUnsaved_ : rightUnsaved_) || !(left ? leftDirtyLines_ : rightDirtyLines_).isEmpty();
    }

    int changeCount(bool left) const {
        if (!sideDirty(left)) return 0;
        return qMax<int>((left ? leftDirtyLines_ : rightDirtyLines_).size(), 1);  // unsaved but not line-countable still counts as one
    }

    // Shows the shared dialog when a side has unsaved edits. true = caller may proceed.
    bool confirmDiscard() {
        flushPendingEdits();
        syncFromEditors();
        if (!sideDirty(true) && !sideDirty(false)) return true;
        return confirmUnsavedChanges(this, {leftPath_, changeCount(true)}, {rightPath_, changeCount(false)},
                                     [this](bool left, SaveDone done) { saveSide(left, std::move(done)); });
    }

    // `done` (optional) is called exactly once: immediately for local files, after the write for remote ones.
    void saveSide(bool left, SaveDone done = {}) {
        if (classFileCompare_ || largeFileMode_) {
            const QString reason = largeFileMode_
                                      ? QStringLiteral("Large-file comparisons are read-only.")
                                      : QStringLiteral("Class-file comparisons are read-only.");
            status_->setText(reason);
            if (done) done(false, reason);
            return;
        }
        const QString& path = left ? leftPath_ : rightPath_;
        const bool isVirtual = archives::isVirtual(path);
        RemoteProfile remoteProfile;
        const bool isRemote = RemoteProfileStore::findProfileForPath(path, &remoteProfile);
        if (isRemote || isVirtual) {
            const QString contents = (left ? leftOriginal_ : rightOriginal_).join('\n');
            const QByteArray bytes = contents.toUtf8();
            const QString relativePath = isRemote ? remoteRelativePath(path, remoteProfile) : path;
            const QPointer<TextCompareViewer> view(this);
            status_->setText(::openbc::i18n::t("common.saving_2", QFileInfo(relativePath).fileName()));
            QThreadPool::globalInstance()->start([view, left, path, remoteProfile, relativePath,
                                                  isRemote, contents, bytes, done]() {
                QString error;
                const bool saved = isRemote
                    ? sharedVfsBridge().remoteWriteFile(remoteProfile, relativePath, bytes, &error)
                    : sharedVfsBridge().localWriteFile(relativePath, bytes, &error);
                QMetaObject::invokeMethod(qApp, [view, left, path, contents, saved, error, done]() {
                    if (!view) { if (done) done(false, "The tab was closed."); return; }
                    if (!saved) {
                        const QString reason = "Could not save " + path +
                                               (error.isEmpty() ? QString() : " (" + error + ")");
                        view->status_->setText(reason);
                        if (done) done(false, reason);
                        return;
                    }
                    QStringList& current = left ? view->leftOriginal_ : view->rightOriginal_;
                    if (current.join('\n') == contents) {
                        (left ? view->leftDirtyLines_ : view->rightDirtyLines_).clear();
                        if (left) view->leftUnsaved_ = false; else view->rightUnsaved_ = false;
                        view->refreshDirtyIndicators();
                        view->refreshSideHeader(left);
                    }
                    view->status_->setText(::openbc::i18n::t("text.saved", QFileInfo(path).fileName()));
                    if (done) done(true, QString());
                }, Qt::QueuedConnection);
            });
            return;
        }
        QFile file(path);
        if (path.isEmpty() || !file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            const QString reason = "Could not save " + (path.isEmpty() ? QString("(no file)") : path);
            status_->setText(reason);
            if (done) done(false, reason);
            return;
        }
        QTextStream out(&file);
        out << (left ? leftOriginal_ : rightOriginal_).join('\n');
        file.close();
        (left ? leftDirtyLines_ : rightDirtyLines_).clear();
        if (left) leftUnsaved_ = false; else rightUnsaved_ = false;
        refreshDirtyIndicators();
        refreshSideHeader(left);
        status_->setText(::openbc::i18n::t("text.saved", QFileInfo(path).fileName()));
        // Deliberately no history push: saving must not wipe the undo/redo
        // stacks, otherwise Ctrl+Z after a save would have nothing to walk
        // back to.
        if (done) done(true, QString());
    }

    // `row` is the row the preview was showing (see DiffLinePreview::contextRow); -1 = the current row.
    void applyPreviewEdit(bool left, const QString& text, int row = -1) {
        if (classFileCompare_ || largeFileMode_) return;
        if (row < 0) row = currentRow_;
        if (row < 0 || row >= rows_.size()) return;
        LineNumberEditor* editor = left ? leftEditor_ : rightEditor_;
        const int number = left ? rows_[row].leftNumber : rows_[row].rightNumber;
        if (number == 0) return;
        // Flush any debounced typing so the pre-edit state is its own entry.
        flushPendingEdits();
        QTextCursor cursor = cursorAtRow(editor, row);
        cursor.select(QTextCursor::LineUnderCursor);
        cursor.insertText(text);
        editor->setFocus();
        syncFromEditors();
        if (left) leftUnsaved_ = true; else rightUnsaved_ = true;
        pushSideHistory(left);
        refreshSideHeader(left);
        // Put BOTH carets on the edited row. The deferred rebuild restores each editor's caret, and the
        // later of the two decides which row the strip shows; with the carets on different rows the strip
        // used to jump to the other panel's line.
        const bool wasApplying = applyingProgrammaticUpdate_;
        applyingProgrammaticUpdate_ = true;   // caret moves are not edits
        leftEditor_->setTextCursor(cursorAtRow(leftEditor_, row));
        rightEditor_->setTextCursor(cursorAtRow(rightEditor_, row));
        applyingProgrammaticUpdate_ = wasApplying;
        lastFocusedEditor_ = editor;
    }

    // Restores both carets after the documents were replaced. Each restore fires cursorPositionChanged,
    // which re-points the line preview, so the editor the user was working in goes LAST and its row wins.
    void restoreCursors(const CursorSnapshot& leftSnap, const CursorSnapshot& rightSnap) {
        if (focusedEditor() == rightEditor_) {
            restoreCursor(leftEditor_, leftSnap);
            restoreCursor(rightEditor_, rightSnap);
        } else {
            restoreCursor(rightEditor_, rightSnap);
            restoreCursor(leftEditor_, leftSnap);
        }
    }

    QString instrumentationSessionId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString leftPath_;
    QString rightPath_;
    QString leftRaw_;
    QString rightRaw_;
    bool classFileCompare_ = false;
    QString ignoreSample_;
    QStringList leftOriginal_;
    QStringList rightOriginal_;
    QVector<TextDiffLine> rows_;
    QVector<DiffGroup> groups_;

    QToolBar* toolbar_ = nullptr;
    QAction* homeAction_ = nullptr;
    QAction* sessionsAction_ = nullptr;
    QAction* showAllAction_ = nullptr;
    QAction* showDiffsAction_ = nullptr;
    QAction* contextAction_ = nullptr;
    QAction* minorAction_ = nullptr;
    QAction* rulesAction_ = nullptr;
    QAction* formatAction_ = nullptr;
    QAction* decompileJavaAction_ = nullptr;
    QAction* copyAction_ = nullptr;
    QAction* nextSectionAction_ = nullptr;
    QAction* prevSectionAction_ = nullptr;
    QAction* swapAction_ = nullptr;
    QAction* reloadAction_ = nullptr;

    PathSelector* leftSelector_ = nullptr;
    std::unique_ptr<FileChangeController> changes_;  // external-change notice + reload (common/file_change_controller.h)
    PathSelector* rightSelector_ = nullptr;
    QLabel* leftAttrsLabel_ = nullptr;
    QLabel* rightAttrsLabel_ = nullptr;
    QToolButton* leftSaveButton_ = nullptr;
    QToolButton* rightSaveButton_ = nullptr;
    LineNumberEditor* leftEditor_ = nullptr;
    LineNumberEditor* rightEditor_ = nullptr;
    DifferenceOverview* miniMap_ = nullptr;
    DiffLinePreview* preview_ = nullptr;
    DiffNavigator* diffNavigator_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* statusIndicator_ = nullptr;
    QTimer* editabilityFlashTimer_ = nullptr;
    bool editabilityKnown_ = false;
    bool editable_ = true;
    bool editabilityFlashOn_ = false;
    int editabilityTransitionGeneration_ = 0;
    bool largeFileMode_ = false;
    bool largePageLoading_ = false;
    int largePageGeneration_ = 0;
    int largePageIndex_ = -1;
    std::unique_ptr<PlainTextEditorAdapter> leftAdapter_, rightAdapter_;
    PlainTextEditorAdapter& adapterFor(std::unique_ptr<PlainTextEditorAdapter>& slot, QPlainTextEdit* edit) {
        if (!slot) {
            slot = std::make_unique<PlainTextEditorAdapter>(edit);
            slot->nextDifferenceRow = [this](quint64 from) -> std::optional<quint64> {
                for (int i = static_cast<int>(from) + 1; i < rows_.size(); ++i)
                    if (rows_[i].changed && (i == 0 || !rows_[i - 1].changed)) return static_cast<quint64>(i);
                return std::nullopt;
            };
            slot->prevDifferenceRow = [this](quint64 from) -> std::optional<quint64> {
                for (int i = qMin(static_cast<int>(from), static_cast<int>(rows_.size())) - 1; i >= 0; --i)
                    if (rows_[i].changed && (i == 0 || !rows_[i - 1].changed)) return static_cast<quint64>(i);
                return std::nullopt;
            };
            slot->rowForLine = [this, edit](quint64 line1) -> std::optional<quint64> {
                const bool left = edit == static_cast<QPlainTextEdit*>(leftEditor_);
                for (int i = 0; i < rows_.size(); ++i)
                    if ((left ? rows_[i].leftNumber : rows_[i].rightNumber) == static_cast<int>(line1)) return static_cast<quint64>(i);
                return std::nullopt;
            };
        }
        return *slot;
    }
    std::shared_ptr<TextModel> largeModel_;     // global alignment of both files (engine)
    quint64 largeNextRow_ = 0;                  // next aligned row to hand to the editor
    TextModelLoader* largeLoader_ = nullptr;
    int largeLeftLineCount_ = 0;
    int largeRightLineCount_ = 0;
    QProgressBar* progress_ = nullptr;
    int loadGeneration_ = 0;
    bool syncing_ = false;

    int currentRow_ = -1;
    QVector<QTextEdit::ExtraSelection> leftDiffSelections_;
    QVector<QTextEdit::ExtraSelection> rightDiffSelections_;

    bool applyingProgrammaticUpdate_ = false;
    qreal fontSizeOffset_ = 0;
    bool autoReloadPending_ = false;
    bool leftStructurallyEdited_ = false;
    bool rightStructurallyEdited_ = false;

    QVector<ManualAlignment> manualAlignments_;
    bool manualAlignmentPending_ = false;
    bool manualAlignmentSourceIsLeft_ = true;
    int manualAlignmentSourceNumber_ = 0;

    QSet<int> leftDirtyLines_;
    QSet<int> rightDirtyLines_;
    QSet<int> leftDirtyRows_;
    QSet<int> rightDirtyRows_;
    
    // Per-side "has unsaved edits of any kind" flag. Distinct from the
    // leftDirtyLines_/rightDirtyLines_ sets, which only cover copy-to-other
    // -side rows (and drive the green row highlight). Set on any content
    // change; cleared on save and on loadSide. Carried in SideSnapshot so
    // undo/redo restores it.
    bool leftUnsaved_ = false;                                   // <-- new
    bool rightUnsaved_ = false;                                  // <-- new
    qint64 leftBytes_ = -1;   // cached in-memory size shown in the side header while unsaved (-1 = none)
    qint64 rightBytes_ = -1;

    QAction* saveAction_ = nullptr;
    QAction* undoAction_ = nullptr;
    QAction* redoAction_ = nullptr;
    QAction* findAction_ = nullptr;
    QAction* pixelMinimapAction_ = nullptr;
    QMenu* syntaxStyleMenu_ = nullptr;
    QAction* syntaxAutoAction_ = nullptr;
    QAction* syntaxPlainAction_ = nullptr;
    QAction* vibrantStyleAction_ = nullptr;
    QAction* classicStyleAction_ = nullptr;
    QAction* contrastStyleAction_ = nullptr;
    QAction* vscodeDarkStyleAction_ = nullptr;

    SyntaxHighlighter* leftHighlighter_ = nullptr;
    SyntaxHighlighter* rightHighlighter_ = nullptr;
    QVector<QVector<CharSegment>> leftInline_;
    QVector<QVector<CharSegment>> rightInline_;
    FindReplaceBar* findBar_ = nullptr;
    QFrame* ruleBar_ = nullptr;
    QLineEdit* ruleEdit_ = nullptr;
    QString rulesAutoKey_;   // file pair the Rules bar was last opened automatically for (log files)
    QToolButton* ruleClose_ = nullptr;
    QTimer* ruleEditTimer_ = nullptr;

    // Per-side undo/redo history. Each side is an independent stack of
    // historical versions of that side; Ctrl+Z / Ctrl+Y walk only the
    // focused pane's stack (see undoFocusedSide / redoFocusedSide).
    QVector<SideSnapshot> leftHistory_;
    int leftHistoryIndex_ = -1;
    QVector<SideSnapshot> rightHistory_;
    int rightHistoryIndex_ = -1;
    bool restoringHistory_ = false;
    QTimer* leftEditTimer_ = nullptr;
    QTimer* rightEditTimer_ = nullptr;
    // Remembers which pane last actually held focus, so Ctrl+Z still has a
    // target when focus is temporarily on the toolbar or a menu.
    LineNumberEditor* lastFocusedEditor_ = nullptr;
};

}  // namespace openbc::app