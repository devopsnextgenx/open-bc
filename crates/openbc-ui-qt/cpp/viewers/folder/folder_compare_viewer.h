// folder_compare_viewer.h
// ---------------------------------------------------------------------------
// Folder-compare engine and UI: ComparisonRun walks both trees on a
// background thread pool and reports progress/completion; FolderCompareViewer
// is the tab widget (two QTreeWidget panes, toolbar, filters, context menus)
// built on top of it. Extracted unchanged from the original monolithic
// qt_app.cpp - this area wasn't part of the requested text-editor feature
// work, so it is deliberately left as-is rather than risk introducing bugs
// in code that already worked.
//
// Talks to main_window.h only through onTextCompareRequested/onHomeRequested
// style callbacks, so it has no dependency on TextCompareViewer.
// ---------------------------------------------------------------------------
#pragma once

#include <utility>
#include <QAbstractSlider>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSignalBlocker>
#include <QMessageBox>
#include <QPair>
#include <QShortcut>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QProxyStyle>
#include <QPushButton>
#include <QRunnable>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

#include "common/archive_support.h"
#include "common/compare_extensions.h"
#include "common/file_kinds.h"
#include "options/match_policy.h"
#include "common/path_selector.h"
#include "common/file_change_controller.h"
#include "common/java_class_support.h"
#include "remote/remote_profile_store.h"
#include "remote/remote_vfs_bridge.h"
#include "options/app_options.h"
#include "style/qt_style.h"
#include "viewers/folder/folder_model.h"
#include "viewers/picture/picture_extensions.h"
#include "i18n/i18n.h"

namespace openbc::app {

namespace icons = openbc::ui::icons;
using openbc::ui::CompareTree;
using openbc::ui::kPairClassCount;

// ---------------------------------------------------------------------------
// Comparison engine (one instance per refresh of one session)
// ---------------------------------------------------------------------------

struct ComparisonRun : std::enable_shared_from_this<ComparisonRun> {
  // Bookkeeping for one folder level while its children are being compared.
  struct NodeState {
    QTreeWidgetItem *leftItem = nullptr;
    QTreeWidgetItem *rightItem = nullptr;
    std::shared_ptr<NodeState> parent;
    int pendingChildren = 0;
    bool different = false;
    bool leftMissing = false;
    bool rightMissing = false;
    bool mismatched = false; // file on one side, folder on the other
    bool pendingFolders = false;
    quint32 leftMask = 0; // which kinds of status occur below (folder icon)
    quint32 rightMask = 0;
    qint64 leftBytes = 0;
    qint64 rightBytes = 0;
  };

  struct FolderRequest {
    QString leftPath;
    QString rightPath;
    QTreeWidgetItem *leftParent = nullptr;
    QTreeWidgetItem *rightParent = nullptr;
    std::shared_ptr<NodeState> parent;
    bool mismatched = false;
  };

  QPointer<QTreeWidget> leftTree;
  QPointer<QTreeWidget> rightTree;
  QThreadPool pool;
  QList<FolderRequest> folderQueue;
  int activeFolderRequests = 0;
  std::atomic_bool cancelled{false};
  CompareOptions options;
  std::function<void()> onProgress;
  std::function<void()> onComplete;
  std::function<void(const QString &)> onError;
  RemoteProfile leftProfile;
  RemoteProfile rightProfile;
  bool leftRemote = false;
  bool rightRemote = false;
  QSet<QString> ignoredPaths;
  QSet<QString> expandedPaths;
  bool rootItemsCreated = false;
  QString rootLeftPath;
  QString rootRightPath;

  // Totals shown in the pane footers (GUI thread only).
  int leftFiles = 0;
  int rightFiles = 0;
  qint64 leftBytes = 0;
  qint64 rightBytes = 0;

  ComparisonRun(QTreeWidget *left, QTreeWidget *right, CompareOptions opts)
      : leftTree(left), rightTree(right), options(std::move(opts)) {
    pool.setMaxThreadCount(5);
  }

  void start(const QString &leftPath, const QString &rightPath,
             RemoteProfile leftConnection, bool hasLeftConnection,
             RemoteProfile rightConnection, bool hasRightConnection) {
    leftProfile = std::move(leftConnection);
    rightProfile = std::move(rightConnection);
    leftRemote = hasLeftConnection;
    rightRemote = hasRightConnection;
    rootLeftPath = leftPath;
    rootRightPath = rightPath;
    scheduleFolder(leftPath, rightPath, nullptr, nullptr, nullptr, false);
  }

  void scheduleFolder(QString leftPath, QString rightPath,
                      QTreeWidgetItem *leftParent, QTreeWidgetItem *rightParent,
                      std::shared_ptr<NodeState> parent, bool mismatched) {
    folderQueue.push_back({std::move(leftPath), std::move(rightPath),
                           leftParent, rightParent, std::move(parent),
                           mismatched});
    pumpFolderQueue();
  }

  void pumpFolderQueue() {
    constexpr int maxActiveFolderRequests = 2;
    while (!cancelled.load() &&
           activeFolderRequests < maxActiveFolderRequests &&
           !folderQueue.isEmpty()) {
      const FolderRequest request = folderQueue.takeFirst();
      ++activeFolderRequests;
      auto run = shared_from_this();
      auto *task = QRunnable::create([run, request,
                                      leftProfile = run->leftProfile,
                                      leftRemote = run->leftRemote,
                                      rightProfile = run->rightProfile,
                                      rightRemote = run->rightRemote,
                                      rootLeftPath = run->rootLeftPath,
                                      rootRightPath = run->rootRightPath]() {
        if (run->cancelled.load())
          return;
        QString error;
        auto entries = collectEntriesFromEngine(
            request.leftPath, leftProfile, leftRemote, request.rightPath,
            rightProfile, rightRemote, rootLeftPath, rootRightPath,
            run->options, run->cancelled, &error);
        if (run->cancelled.load())
          return;
        QMetaObject::invokeMethod(
            qApp,
            [run, request, entries = std::move(entries), error]() mutable {
              run->completeFolderRequest(request, std::move(entries), error);
            },
            Qt::QueuedConnection);
      });
      task->setAutoDelete(true);
      pool.start(task);
    }
  }

  void completeFolderRequest(const FolderRequest &request,
                             std::vector<EntryPair> entries,
                             const QString &error) {
    if (cancelled.load())
      return;
    --activeFolderRequests;
    populate(entries, request.leftParent, request.rightParent, request.parent,
             request.leftPath.isEmpty(), request.rightPath.isEmpty(),
             request.mismatched, error);
    if (!error.isEmpty() && onError)
      onError(error);
    pumpFolderQueue();
  }

  static QString childPath(const QString &parent, const QString &name) {
    if (parent.contains("://")) {
      return parent.endsWith('/') ? parent + name : parent + '/' + name;
    }
    return QDir(parent).filePath(name);
  }

  static SideInfo makeEngineSide(const VfsCompareSide &source,
                                 const QString &name, const QString &parent) {
    SideInfo side;
    if (!source.exists)
      return side;
    side.exists = true;
    side.isDir = source.isDir;
    side.isLink = source.isLink;
    side.name = name;
    side.path = childPath(parent, name);
    side.ext = side.isDir ? QString() : QFileInfo(name).suffix();
    side.size = source.size;
    side.modified = source.modified;
    if (side.isDir)
      side.attrs = "D";
    return side;
  }

  static QString relativeFilterPath(const QString &root, const QString &path) {
    if (root.contains("://")) {
      QString relative = path.mid(root.size());
      while (relative.startsWith('/'))
        relative.remove(0, 1);
      return relative;
    }
    return QDir::fromNativeSeparators(QDir(root).relativeFilePath(path));
  }

  static std::vector<EntryPair>
  collectEntriesFromEngine(const QString &leftPath,
                           const RemoteProfile &leftProfile, bool leftRemote,
                           const QString &rightPath,
                           const RemoteProfile &rightProfile, bool rightRemote,
                           const QString &rootLeftPath,
                           const QString &rootRightPath,
                           const CompareOptions &options,
                           const std::atomic_bool &cancelled, QString *error) {
    QList<VfsCompareEntry> rows;
    if (!sharedVfsBridge().compareFolderLevel(
            leftPath, leftProfile, leftRemote, rightPath, rightProfile,
            rightRemote, false, options.ignoreTimestamps, &rows, error)) {
      return {};
    }
    std::vector<EntryPair> entries;
    entries.reserve(static_cast<size_t>(rows.size()));
    for (const VfsCompareEntry &row : rows) {
      if (cancelled.load())
        break;
      EntryPair entry;
      entry.left = makeEngineSide(row.left, row.name, leftPath);
      entry.right = makeEngineSide(row.right, row.name, rightPath);
      const bool isFolder =
          (entry.left.exists && entry.left.isDir) ||
          (entry.right.exists && entry.right.isDir);
      const bool leftExists = entry.left.exists;
      const QString filterPath =
          leftExists ? entry.left.path : entry.right.path;
      const QString filterRoot =
          leftExists ? rootLeftPath : rootRightPath;
      const QString relativePath = relativeFilterPath(filterRoot, filterPath);
      if (isFolder
              ? (!options.includeFolders.matchesOrHasMatchingDescendant(
                     relativePath) ||
                 options.excludeFolders.matches(relativePath))
              : (!options.includeFiles.matches(relativePath) ||
                 options.excludeFiles.matches(relativePath))) {
        continue;
      }
      // A differing archive pair (zip, 7z, tar.gz, ...) is shown as a folder pair. Archives that
      // look equal, and archives inside archives, stay plain files so a compare never unpacks
      // everything it walks past; a double-click still opens them (see openTextCompare).
      if (options.archivesAsFolders && entry.left.exists && entry.right.exists &&
          !entry.left.isDir && !entry.right.isDir && !entry.left.isLink &&
          !entry.right.isLink && row.status != "equal" &&
          archives::isArchiveName(row.name) && archives::depth(leftPath) == 0 &&
          archives::depth(rightPath) == 0) {
        entry.left.isDir = entry.right.isDir = true;
        entry.left.attrs = entry.right.attrs = "D";
      }
      entry.recurse =
          (entry.left.exists && entry.left.isDir && !entry.left.isLink) ||
          (entry.right.exists && entry.right.isDir && !entry.right.isLink);
      const bool mismatched = entry.left.exists && entry.right.exists &&
                              (entry.left.isDir != entry.right.isDir ||
                               entry.left.isLink != entry.right.isLink);
      if (mismatched) {
        entry.leftStatus = entry.rightStatus = RowStatus::Different;
        entry.pairClass = PairClass::Different;
      } else if (entry.recurse) {
        entry.leftStatus = entry.rightStatus = RowStatus::Pending;
        entry.pairClass = PairClass::Pending;
      } else if (row.status == "equal") {
        entry.leftStatus = entry.rightStatus = RowStatus::Equal;
        entry.pairClass = PairClass::Same;
      } else if (row.status == "missing") {
        entry.leftStatus = entry.rightStatus = RowStatus::Orphan;
        entry.pairClass =
            entry.left.exists ? PairClass::OrphanLeft : PairClass::OrphanRight;
      } else if (row.status == "left-newer") {
        entry.leftStatus = RowStatus::Newer;
        entry.rightStatus = RowStatus::Older;
        entry.pairClass = PairClass::LeftNewer;
      } else if (row.status == "right-newer") {
        entry.leftStatus = RowStatus::Older;
        entry.rightStatus = RowStatus::Newer;
        entry.pairClass = PairClass::RightNewer;
      } else {
        entry.leftStatus = entry.rightStatus = RowStatus::Different;
        entry.pairClass = PairClass::Different;
      }
      entries.push_back(std::move(entry));
    }
    std::sort(entries.begin(), entries.end(),
              [](const EntryPair &left, const EntryPair &right) {
                const bool leftDir = (left.left.exists && left.left.isDir) ||
                                     (left.right.exists && left.right.isDir);
                const bool rightDir = (right.left.exists && right.left.isDir) ||
                                      (right.right.exists && right.right.isDir);
                if (leftDir != rightDir)
                  return leftDir;
                const QString &leftName =
                    left.left.exists ? left.left.name : left.right.name;
                const QString &rightName =
                    right.left.exists ? right.left.name : right.right.name;
                return QString::compare(leftName, rightName,
                                        Qt::CaseInsensitive) < 0;
              });
    return entries;
  }

  void scheduleFileComparison(const EntryPair &entry, QTreeWidgetItem *leftItem,
                              QTreeWidgetItem *rightItem,
                              const std::shared_ptr<NodeState> &state) {
    auto run = shared_from_this();
    const int leftRevision =
        leftItem ? leftItem->data(0, kCompareRevisionRole).toInt() : 0;
    const int rightRevision =
        rightItem ? rightItem->data(0, kCompareRevisionRole).toInt() : 0;
    auto *task = QRunnable::create([run, entry, leftItem, rightItem, state,
                                    leftRevision, rightRevision]() {
      if (run->cancelled.load())
        return;
      RemoteProfile leftProfile = run->leftProfile;
      RemoteProfile rightProfile = run->rightProfile;
      QString error;
      const bool leftRemote =
          run->leftRemote ||
          RemoteProfileStore::findProfileForPath(entry.left.path, &leftProfile);
      const bool rightRemote =
          run->rightRemote || RemoteProfileStore::findProfileForPath(
                                  entry.right.path, &rightProfile);
      bool equal = false;
      const bool compared = sharedVfsBridge().compareFiles(
          entry.left.path, leftProfile, leftRemote, entry.right.path,
          rightProfile, rightRemote, &equal, &error);
      QMetaObject::invokeMethod(
          qApp,
          [run, leftItem, rightItem, state, leftRevision, rightRevision,
           compared, equal, error]() {
            if (run->cancelled.load())
              return;
            if ((leftItem && leftItem->data(0, kCompareRevisionRole).toInt() !=
                                 leftRevision) ||
                (rightItem &&
                 rightItem->data(0, kCompareRevisionRole).toInt() !=
                     rightRevision)) {
              if (leftItem) {
                const auto status = static_cast<RowStatus>(
                    leftItem->data(0, kStatusRole).toInt());
                state->leftMask |= statusBit(status);
                state->different =
                    state->different || leftItem->data(0, kClassRole).toInt() !=
                                            static_cast<int>(PairClass::Same);
              }
              if (rightItem) {
                const auto status = static_cast<RowStatus>(
                    rightItem->data(0, kStatusRole).toInt());
                state->rightMask |= statusBit(status);
              }
              if (--state->pendingChildren == 0)
                run->finishNode(state);
              return;
            }
            const RowStatus leftStatus =
                compared ? equal ? RowStatus::Equal : RowStatus::Different
                         : RowStatus::Pending;
            const RowStatus rightStatus = leftStatus;
            const PairClass pairClass =
                compared ? equal ? PairClass::Same : PairClass::Different
                         : PairClass::Pending;
            for (auto *item : {leftItem, rightItem}) {
              if (!item)
                continue;
              const RowStatus status =
                  item == leftItem ? leftStatus : rightStatus;
              item->setData(0, kStatusRole, static_cast<int>(status));
              item->setData(0, kClassRole, static_cast<int>(pairClass));
              item->setData(0, kFolderStatusMaskRole, statusBit(status));
              item->setIcon(0, icons::markerIcon(status));
              applyStatusMarker(item, status);
              applyRowStyle(item, status, false);
            }
            state->different = state->different || pairClass != PairClass::Same;
            state->pendingFolders = state->pendingFolders || !compared;
            if (leftItem)
              state->leftMask |= statusBit(leftStatus);
            if (rightItem)
              state->rightMask |= statusBit(rightStatus);
            if (!compared && run->onError)
              run->onError(error);
            if (--state->pendingChildren == 0)
              run->finishNode(state);
          },
          Qt::QueuedConnection);
    });
    task->setAutoDelete(true);
    pool.start(task);
  }

  void populate(const std::vector<EntryPair> &entries,
                QTreeWidgetItem *leftParent, QTreeWidgetItem *rightParent,
                const std::shared_ptr<NodeState> &parent, bool leftMissing,
                bool rightMissing, bool mismatched, const QString &error = {}) {
    if (cancelled.load() || !leftTree || !rightTree) {
      return;
    }
    if (!parent && !rootItemsCreated) {
      rootItemsCreated = true;
      leftTree->clear();
      rightTree->clear();
    }
    auto state = std::make_shared<NodeState>();
    state->leftItem = leftParent;
    state->rightItem = rightParent;
    state->parent = parent;
    state->leftMissing = leftMissing;
    state->rightMissing = rightMissing;
    state->mismatched = mismatched;
    state->different = !error.isEmpty();
    if (state->different) {
      if (leftParent && leftParent->data(0, kIsDirRole).toBool())
        state->leftMask |= statusBit(RowStatus::Different);
      if (rightParent && rightParent->data(0, kIsDirRole).toBool())
        state->rightMask |= statusBit(RowStatus::Different);
    }

    for (const auto &entry : entries) {
      if ((!entry.left.path.isEmpty() &&
           ignoredPaths.contains(entry.left.path)) ||
          (!entry.right.path.isEmpty() &&
           ignoredPaths.contains(entry.right.path))) {
        continue;
      }
      const bool hashPending =
          options.checkContent && entry.left.exists && entry.right.exists &&
          !entry.left.isDir && !entry.right.isDir && !entry.left.isLink &&
          !entry.right.isLink && entry.left.size == entry.right.size;
      const RowStatus leftStatus =
          hashPending ? RowStatus::Pending : entry.leftStatus;
      const RowStatus rightStatus =
          hashPending ? RowStatus::Pending : entry.rightStatus;
      const PairClass pairClass =
          hashPending ? PairClass::Pending : entry.pairClass;
      auto *leftItem =
          addRow(leftTree, entry.left, leftStatus, pairClass, leftParent);
      auto *rightItem =
          addRow(rightTree, entry.right, rightStatus, pairClass, rightParent);

      if (entry.left.exists && !entry.left.isDir) {
        ++leftFiles;
        leftBytes += entry.left.size;
        state->leftBytes += entry.left.size;
      }
      if (entry.right.exists && !entry.right.isDir) {
        ++rightFiles;
        rightBytes += entry.right.size;
        state->rightBytes += entry.right.size;
      }

      if (entry.recurse) {
        if (entry.pairClass == PairClass::Different) {
          state->different = true;
          if (entry.left.exists)
            state->leftMask |= statusBit(RowStatus::Different);
          if (entry.right.exists)
            state->rightMask |= statusBit(RowStatus::Different);
        }
        if (leftItem && entry.left.isDir) {
          leftItem->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        }
        if (rightItem && entry.right.isDir) {
          rightItem->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        }
        for (auto *item : {leftItem, rightItem}) {
          if (item && item->data(0, kIsDirRole).toBool()) {
            item->setData(0, kChildrenLoadedRole, true);
          }
        }
        const bool childMismatched = entry.left.exists && entry.right.exists &&
                                     (entry.left.isDir != entry.right.isDir ||
                                      entry.left.isLink != entry.right.isLink);
        const QString leftPath = entry.left.isDir ? entry.left.path : QString();
        const QString rightPath =
            entry.right.isDir ? entry.right.path : QString();
        ++state->pendingChildren;
        scheduleFolder(leftPath, rightPath, leftItem, rightItem, state,
                       childMismatched);
        if (leftItem && leftItem->data(0, kIsDirRole).toBool() &&
            expandedPaths.contains(leftItem->data(0, kPathRole).toString())) {
          leftItem->setExpanded(true);
        } else if (rightItem && rightItem->data(0, kIsDirRole).toBool() &&
                   expandedPaths.contains(
                       rightItem->data(0, kPathRole).toString())) {
          rightItem->setExpanded(true);
        }
      } else if (hashPending) {
        ++state->pendingChildren;
        scheduleFileComparison(entry, leftItem, rightItem, state);
      } else {
        if (entry.pairClass != PairClass::Same) {
          state->different = true;
        }
        if (entry.pairClass == PairClass::OrphanLeft ||
            entry.pairClass == PairClass::OrphanRight) {
          state->leftMask |= statusBit(RowStatus::Orphan);
          state->rightMask |= statusBit(RowStatus::Orphan);
        } else {
          if (entry.left.exists)
            state->leftMask |= statusBit(entry.leftStatus);
          if (entry.right.exists)
            state->rightMask |= statusBit(entry.rightStatus);
        }
      }
    }
    refreshFolderPair(leftParent, rightParent);
    if (onProgress) {
      onProgress();
    }
    // Only complete once every sub-folder below has completed too.
    if (state->pendingChildren == 0) {
      finishNode(state);
    }
  }

  static void finishFolderItem(QTreeWidgetItem *item, quint32 mask,
                               qint64 bytes) {
    if (!item || !item->data(0, kIsDirRole).toBool()) {
      return;
    }
    item->setData(0, kFolderStatusMaskRole, static_cast<quint32>(mask));
    item->setIcon(0, icons::folderIconForMask(mask));
    item->setText(3, formatSize(bytes));
    applyStatusMarker(
        item, static_cast<RowStatus>(item->data(0, kStatusRole).toInt()));
  }

  static void refreshFolderPair(QTreeWidgetItem *leftFolder,
                                QTreeWidgetItem *rightFolder) {
    if (!leftFolder || !rightFolder)
      return;

    bool different = leftFolder->data(0, kClassRole).toInt() ==
                         static_cast<int>(PairClass::Different) ||
                     rightFolder->data(0, kClassRole).toInt() ==
                         static_cast<int>(PairClass::Different);
    bool matched = false;
    quint32 leftMask = 0;
    quint32 rightMask = 0;
    const int count =
        std::min(leftFolder->childCount(), rightFolder->childCount());
    for (int index = 0; index < count; ++index) {
      auto *leftChild = leftFolder->child(index);
      auto *rightChild = rightFolder->child(index);
      leftMask |= leftChild->data(0, kFolderStatusMaskRole).toUInt();
      rightMask |= rightChild->data(0, kFolderStatusMaskRole).toUInt();
      const auto pairClass =
          static_cast<PairClass>(leftChild->data(0, kClassRole).toInt());
      different = different || (pairClass != PairClass::Same &&
                                pairClass != PairClass::Pending);
      matched = matched || pairClass == PairClass::Same;
    }

    const RowStatus status = different ? RowStatus::Different
                             : matched ? RowStatus::Equal
                                       : RowStatus::Pending;
    const PairClass pairClass = different ? PairClass::Different
                                : matched ? PairClass::Same
                                          : PairClass::Pending;
    for (auto *item : {leftFolder, rightFolder}) {
      item->setData(0, kStatusRole, static_cast<int>(status));
      item->setData(0, kClassRole, static_cast<int>(pairClass));
      item->setData(0, kFolderStatusMaskRole,
                    item == leftFolder ? leftMask : rightMask);
      if (item->data(0, kIsDirRole).toBool()) {
        item->setIcon(0, icons::folderIconForMask(
                             item == leftFolder ? leftMask : rightMask));
      }
      applyStatusMarker(item, status);
    }
  }

  static void refreshAncestorFolders(QTreeWidgetItem *leftItem,
                                     QTreeWidgetItem *rightItem) {
    auto *leftParent = leftItem ? leftItem->parent() : nullptr;
    auto *rightParent = rightItem ? rightItem->parent() : nullptr;
    while (leftParent && rightParent) {
      refreshFolderPair(leftParent, rightParent);
      leftParent = leftParent->parent();
      rightParent = rightParent->parent();
    }
  }

  void finishNode(const std::shared_ptr<NodeState> &state) {
    if (cancelled.load()) {
      return;
    }
    const bool orphan =
        !state->mismatched && (state->leftMissing || state->rightMissing);
    if ((state->leftMissing || state->rightMissing) && !state->mismatched) {
      state->leftMask |= statusBit(RowStatus::Orphan);
      state->rightMask |= statusBit(RowStatus::Orphan);
    }
    if (state->mismatched) {
      if (state->leftItem && state->leftItem->data(0, kIsDirRole).toBool())
        state->leftMask |= statusBit(RowStatus::Different);
      if (state->rightItem && state->rightItem->data(0, kIsDirRole).toBool())
        state->rightMask |= statusBit(RowStatus::Different);
    } else if (!orphan && !state->different && !state->pendingFolders) {
      if (state->leftItem)
        state->leftMask |= statusBit(RowStatus::Equal);
      if (state->rightItem)
        state->rightMask |= statusBit(RowStatus::Equal);
    }
    const bool different = state->different || orphan || state->mismatched;

    if (state->leftItem || state->rightItem) {
      if (!state->mismatched) {
        RowStatus status = RowStatus::Equal;
        PairClass pairClass = PairClass::Same;
        if (orphan) {
          status = RowStatus::Orphan;
          pairClass = state->leftMissing ? PairClass::OrphanRight
                                         : PairClass::OrphanLeft;
        } else if (state->different) {
          status = RowStatus::Different;
          pairClass = PairClass::Different;
        } else if (state->pendingFolders) {
          status = RowStatus::Pending;
          pairClass = PairClass::Pending;
        }
        for (auto *item : {state->leftItem, state->rightItem}) {
          if (item) {
            item->setData(0, kStatusRole, static_cast<int>(status));
            item->setData(0, kClassRole, static_cast<int>(pairClass));
          }
        }
      }
      finishFolderItem(state->leftItem, state->leftMask, state->leftBytes);
      finishFolderItem(state->rightItem, state->rightMask, state->rightBytes);
      refreshAncestorFolders(state->leftItem, state->rightItem);
    }

    if (state->parent) {
      auto parent = state->parent;
      parent->different = parent->different || different;
      parent->leftMask |= state->leftMask;
      parent->rightMask |= state->rightMask;
      parent->leftBytes += state->leftBytes;
      parent->rightBytes += state->rightBytes;
      if (--parent->pendingChildren == 0) {
        finishNode(parent);
      }
    } else if (onComplete) {
      onComplete();
    }
  }
};

class CompareStatusGutter : public QFrame {
public:
  explicit CompareStatusGutter(CompareTree *source, QWidget *parent = nullptr)
      : QFrame(parent), source_(source) {
    setObjectName("gutterBody");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    if (!source_)
      return;

    auto *model = source_->model();
    connect(model, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &, const QModelIndex &,
                   const QList<int> &) { update(); });
    connect(model, &QAbstractItemModel::rowsInserted, this,
            [this](const QModelIndex &, int, int) { update(); });
    connect(model, &QAbstractItemModel::rowsRemoved, this,
            [this](const QModelIndex &, int, int) { update(); });
    connect(model, &QAbstractItemModel::layoutChanged, this,
            [this]() { update(); });
    connect(source_->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { update(); });
    connect(source_, &QTreeWidget::itemExpanded, this,
            [this](QTreeWidgetItem *) { update(); });
    connect(source_, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *) { update(); });
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    QFrame::paintEvent(event);
    if (!source_)
      return;

    QPainter painter(this);
    painter.setClipRect(event->rect());
    std::function<void(QTreeWidgetItem *)> paintItem =
        [&](QTreeWidgetItem *item) {
          const QRect sourceRect = source_->visualItemRect(item);
          if (!sourceRect.isEmpty()) {
            const QPoint globalTopLeft =
                source_->viewport()->mapToGlobal(sourceRect.topLeft());
            const QRect rowRect(mapFromGlobal(globalTopLeft),
                                sourceRect.size());
            if (rowRect.intersects(event->rect())) {
              const auto pairClass =
                  static_cast<PairClass>(item->data(0, kClassRole).toInt());
              icons::markerIcon(statusForPair(pairClass))
                  .paint(&painter,
                         QRect(rowRect.center().x() - 8,
                               rowRect.center().y() - 8, 16, 16),
                         Qt::AlignCenter);
            }
          }
          if (item->isExpanded()) {
            for (int index = 0; index < item->childCount(); ++index) {
              paintItem(item->child(index));
            }
          }
        };
    for (int index = 0; index < source_->topLevelItemCount(); ++index) {
      paintItem(source_->topLevelItem(index));
    }
  }

private:
  static RowStatus statusForPair(PairClass pairClass) {
    switch (pairClass) {
    case PairClass::Same:
      return RowStatus::Equal;
    case PairClass::OrphanLeft:
    case PairClass::OrphanRight:
      return RowStatus::Orphan;
    case PairClass::LeftNewer:
    case PairClass::RightNewer:
      return RowStatus::Newer;
    case PairClass::Different:
      return RowStatus::Different;
    case PairClass::Pending:
      return RowStatus::Pending;
    }
    return RowStatus::Pending;
  }

  QTreeWidget *source_ = nullptr;
};

// A run may be released by a worker thread (its tasks hold references). Its
// QThreadPool must never be destroyed from one of its own threads, so the
// final delete is always bounced to the GUI thread.
std::shared_ptr<ComparisonRun> makeRun(QTreeWidget *left, QTreeWidget *right,
                                       CompareOptions options) {
  return std::shared_ptr<ComparisonRun>(
      new ComparisonRun(left, right, std::move(options)),
      [](ComparisonRun *run) {
        if (QThread::currentThread() ==
            QCoreApplication::instance()->thread()) {
          delete run;
        } else {
          QMetaObject::invokeMethod(
              qApp, [run]() { delete run; }, Qt::QueuedConnection);
        }
      });
}

// ---------------------------------------------------------------------------
// One tab = one independent folder comparison. All of its commands, options,
// filters and log live inside the tab, so nothing leaks across sessions.
// ---------------------------------------------------------------------------

class FolderCompareViewer : public QWidget {
public:
  using ViewerCallback = std::function<void(const QString &, const QString &)>;
  std::function<void()> onTitleChanged;
  std::function<void(const QString &, const QString &, const QString &,
                     const QString &)>
      onTextCompare;
  // Image files (see pictureExtensions()) open here - left path, right path -
  // instead of in the text diff. Either path may be empty (orphan row). When
  // this is not installed, images fall back to the text compare as before.
  std::function<void(const QString &, const QString &)> onPictureCompare;
  // 3D model files (see model3dExtensions in file_kinds.h) open here - left
  // path, right path, either may be empty - instead of in the text diff. When
  // this is not installed, 3D files fall back to the text compare as before.
  std::function<void(const QString &, const QString &)> onModel3dCompare;
  // Spreadsheets / CSV (xlsx, xls, xlsb, ods, csv, tsv), registry exports
  // (.reg) and audio/video containers (metadata compare) open here - left path,
  // right path, either may be empty. When a callback is not installed, those
  // files fall back to the text compare as before. onHexCompare has no
  // extension rule: it is only reached from the "Compare as Hex" context-menu
  // entry.
  std::function<void(const QString &, const QString &)> onTableCompare;
  std::function<void(const QString &, const QString &)> onRegistryCompare;
  std::function<void(const QString &, const QString &)> onMediaCompare;
  std::function<void(const QString &, const QString &)> onHexCompare;
  // Compiled binaries / shared libraries (.exe .dll .so .dylib ...): Binary Compare.
  std::function<void(const QString &, const QString &)> onBinaryCompare;
  std::function<void(const QString &, const QString &)> onNewFolderCompare;
  // Opens Tools > Options on the page with this title; returns true when OK was pressed (the
  // file-matching rules may have changed, so the comparison is refreshed).
  std::function<bool(const QString &)> onOpenOptions;
  std::function<void(const QString &, const QString &)> onComparisonRequested;

  // What a right-click landed on. Copied by value: the context menu runs a
  // nested event loop and the rows may be rebuilt while it is open, so it
  // must never hold on to QTreeWidgetItem pointers.
  enum class Side { Left, Right };
  struct NodeContext {
    Side side = Side::Left;
    bool isDir = false;
    bool existsHere = false; // false on the placeholder row of an orphan
    QString path;            // node on the clicked side (empty if missing)
    QString otherPath;       // its counterpart on the other side (may be empty)
    QString parentPath;      // folder in which create actions add entries
    QString leftParentPath;
    QString rightParentPath;

    // One selected row of the clicked side's tree. Everything a batch action needs is copied
    // here (paths only, no item pointers) for the same reason as NodeContext itself.
    struct SelectedNode {
      QString path;       // row on the clicked side (empty on a placeholder row)
      QString otherPath;  // its counterpart on the other side (may be empty)
      QString leftParentPath;
      QString rightParentPath;
      bool isDir = false;
    };
    // Every selected row of the clicked side (Ctrl / Shift selection). Always holds at least the
    // clicked row when there is one; empty only for a click on empty space.
    QList<SelectedNode> selection;

    QString displayPath() const { return existsHere ? path : otherPath; }
  };

  // Extension points for the "Open With" and "Explorer" submenus. Their real
  // content can be supplied by application integrations; local fallbacks are
  // provided when no provider is installed.
  std::function<void(QMenu *, const NodeContext &)> populateOpenWithMenu;
  std::function<void(QMenu *, const NodeContext &)> populateExplorerMenu;

  explicit FolderCompareViewer(QSettings *preferences = nullptr,
                               QWidget *parent = nullptr)
      : QWidget(parent), preferences_(preferences) {
    createActions();
    buildUi();
    connectSignals();
    // A changed folder level (entries added / removed / resized) marks the listing outdated;
    // Reload Latest simply refreshes the comparison.
    changes_ = std::make_unique<FileChangeController>(this, [this](std::uint8_t) { refresh(); }, /*wholeTab=*/true);
    for (auto *action : findChildren<QAction *>()) {
      action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
      addAction(action);
    }
  }

  ~FolderCompareViewer() override { cancelRun(); }

  // ---- menu integration (the main window shows the *current* tab's actions)
  QList<QAction *> actionsMenuItems() const {
    return {compareAction_, refreshAction_,     swapAction_,
            nullptr,        selectLeftAction_,  selectRightAction_,
            nullptr,        contentsAction_,    timestampsAction_,
            archivesAction_, nullptr,           filterApplyAction_,
            filterClearAction_};
  }
  QList<QAction *> editMenuItems() const { return {editSelectionAction_}; }
  QList<QAction *> searchMenuItems() const { return {findAction_}; }
  QList<QAction *> viewMenuItems() const {
    QList<QAction *> items;
    for (auto *action : showActions_)
      items << action;
    items << nullptr << minorAction_ << nullptr << expandAllAction_ << collapseAllAction_
          << nullptr << consoleAction_;
    return items;
  }
  QList<QAction *> toolsMenuItems() const { return {optionsAction_}; }

  // ---- state
  QString leftText() const { return pathText(leftPath_); }
  QString rightText() const { return pathText(rightPath_); }

  // Drop target entry point (common/drop_router.h): an empty argument leaves that side untouched,
  // so one dropped folder never fills both sides. A lone side is simply listed (see refresh()).
  void applyDroppedPaths(const QString &left, const QString &right) {
    setPaths(left.isEmpty() ? leftText() : left, right.isEmpty() ? rightText() : right);
    refresh();
  }

  void setPaths(const QString &left, const QString &right) {
    setPath(leftPath_, left);
    setPath(rightPath_, right);
    updateTitle();
  }

  QString title() const {
    const QString l = folderLabel(leftText());
    const QString r = folderLabel(rightText());
    if (l.isEmpty() && r.isEmpty()) {
      return "New Folder Compare";
    }
    return (l.isEmpty() ? QString("...") : l) + " \u2194 " +
           (r.isEmpty() ? QString("...") : r);
  }

  QString detailedTitle() const {
    return QDir::toNativeSeparators(leftText()) + "  <->  " +
           QDir::toNativeSeparators(rightText());
  }

  QString instrumentationSessionId() const { return instrumentationSessionId_; }

  void setOptionsStore(OptionsStore *store) {
    optionsStore_ = store;
    if (!optionsStore_)
      return;
    const AppOptions& options = optionsStore_->options();
    if (contentsAction_)
      contentsAction_->setChecked(options.byteForByte);
    if (timestampsAction_)
      timestampsAction_->setChecked(options.ignoreModifyTimestamp);

    if (options.defaultFolderFilterPreset.isEmpty()) {
      includeFilesText_ = "*.*";
      excludeFilesText_.clear();
      includeFoldersText_ = "*";
      excludeFoldersText_ = ".git\nnode_modules";
    } else {
      for (const FolderFilterPreset& preset : options.folderFilterPresets) {
        if (preset.name == options.defaultFolderFilterPreset) {
          setFilterTexts(preset);
          break;
        }
      }
    }
    filterCombo_->setEditText(includeFilesText_);
  }

  void copySettingsFrom(const FolderCompareViewer &other) {
    modeCombo_->setCurrentIndex(other.modeCombo_->currentIndex());
    contentsAction_->setChecked(other.contentsAction_->isChecked());
    timestampsAction_->setChecked(other.timestampsAction_->isChecked());
    archivesAction_->setChecked(other.archivesAction_->isChecked());
    filterCombo_->setEditText(other.filterCombo_->currentText());
    includeFilesText_ = other.includeFilesText_;
    excludeFilesText_ = other.excludeFilesText_;
    includeFoldersText_ = other.includeFoldersText_;
    excludeFoldersText_ = other.excludeFoldersText_;
    for (int i = 0; i < kPairClassCount; ++i) {
      showActions_[i]->setChecked(other.showActions_[i]->isChecked());
    }
    minorAction_->setChecked(other.minorAction_->isChecked());
  }

  void log(const QString &message) {
    console_->appendPlainText(
        QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss") + "  " +
        message);
  }

  void cancelRun() {
    if (run_) {
      run_->cancelled.store(true);
      run_.reset();
    }
  }

  void refresh() {
    expandedPaths_.clear();
    rememberExpandedPaths(leftTree_, expandedPaths_);
    rememberExpandedPaths(rightTree_, expandedPaths_);
    captureViewStateForRefresh();  // same folder pair: keep scroll position and selection
    cancelRun();

    const QString left = leftText();
    const QString right = rightText();
    remember(leftPath_, left);
    remember(rightPath_, right);
    if (changes_) { // watch the listed level of each side (remote levels are polled)
      auto isFolder = [](const QString &p) {
        RemoteProfile profile;
        return !p.isEmpty() && (RemoteProfileStore::findProfileForPath(p, &profile) || QFileInfo(p).isDir());
      };
      changes_->track(0, isFolder(left) ? left : QString(), /*isDirectory=*/true);
      changes_->track(1, isFolder(right) ? right : QString(), /*isDirectory=*/true);
    }
    remember(filterCombo_, filterCombo_->currentText().trimmed());
    updateTitle();
    updateFooter();

    if (left.isEmpty() && right.isEmpty()) {
      pendingView_.valid = false;
      leftTree_->clear();
      rightTree_->clear();
      log(::openbc::i18n::t("folder.select_a_folder_to_list_or"));
      return;
    }
    // One side picked, the other still blank: list that side on its own
    // (every entry shows up as orphaned against the missing side)
    // instead of waiting for both paths before anything is shown -
    // collectEntriesFromEngine/compareFolderLevel already support an
    // absent side (see the left/rightPresent flags on
    // openbc_engine_compare_folder_level), only this guard was stopping
    // it from ever being used that way.
    if (!left.isEmpty() && !right.isEmpty() && onComparisonRequested)
      onComparisonRequested(left, right);

    RemoteProfile leftProfile, rightProfile;
    const bool leftRemote =
        !left.isEmpty() &&
        RemoteProfileStore::findProfileForPath(left, &leftProfile);
    const bool rightRemote =
        !right.isEmpty() &&
        RemoteProfileStore::findProfileForPath(right, &rightProfile);
    if (!left.isEmpty() && !leftRemote && !QFileInfo(left).isDir() &&
        !archives::acceptsAsFolder(left)) {
      pendingView_.valid = false;
      leftTree_->clear();
      rightTree_->clear();
      log(::openbc::i18n::t("folder.left_folder_not_found", QDir::toNativeSeparators(left)));
      return;
    }
    if (!right.isEmpty() && !rightRemote && !QFileInfo(right).isDir() &&
        !archives::acceptsAsFolder(right)) {
      pendingView_.valid = false;
      leftTree_->clear();
      rightTree_->clear();
      log(::openbc::i18n::t("folder.right_folder_not_found", QDir::toNativeSeparators(right)));
      return;
    }

    leftFree_->setText(left.isEmpty() ? QString()
                       : leftRemote   ? "-"
                                      : freeSpaceText(left));
    rightFree_->setText(right.isEmpty() ? QString()
                        : rightRemote   ? "-"
                                        : freeSpaceText(right));

    CompareOptions options;
    options.checkContent = contentsAction_->isChecked();
    options.ignoreTimestamps = timestampsAction_->isChecked();
    options.archivesAsFolders = archivesAction_->isChecked();
    includeFilesText_ = filterCombo_->currentText();
    options.includeFiles = NameFilter::parse(includeFilesText_);
    options.excludeFiles = NameFilter::parse(excludeFilesText_, false);
    options.includeFolders = NameFilter::parse(includeFoldersText_);
    options.excludeFolders = NameFilter::parse(excludeFoldersText_, false);

    run_ = makeRun(leftTree_, rightTree_, std::move(options));
    run_->ignoredPaths = ignoredPaths_;
    run_->expandedPaths = expandedPaths_;
    const ComparisonRun *expected = run_.get();
    run_->onProgress = [this, expected]() {
      if (run_.get() == expected) {
        updateFooter();
        restoreViewState(/*final=*/false);  // as soon as the remembered top row exists again
      }
    };
    run_->onComplete = [this, expected]() {
      if (run_.get() != expected)
        return;
      // The comparison has opened any remote connection by now: start the folder watches that
      // refresh() could not (it only watches the two listed levels, never the tree below them).
      if (changes_)
        changes_->trackPending();
      updateFooter();
      applyViewFilter();
      if (pendingEditPath_.isEmpty())  // a freshly created entry takes the view instead
        restoreViewState(/*final=*/true);
      pendingView_.valid = false;
      focusPendingEdit();
      log(::openbc::i18n::t("folder.folder_comparison_completed"));
    };
    run_->onError = [this, expected](const QString &error) {
      if (run_.get() != expected)
        return;
      log(::openbc::i18n::t("folder.folder_comparison_failed", error));
    };
    if (!left.isEmpty() && !right.isEmpty()) {
      log(::openbc::i18n::t("folder.load_comparison", QDir::toNativeSeparators(left), QDir::toNativeSeparators(right)));
      if (contentsAction_->isChecked()) {
        log(::openbc::i18n::t("folder.comparing_folder_contents_byte_for_byte"));
      } else if (!timestampsAction_->isChecked() && matchpolicy::enabled()) {
        // Per-file-type matching (Tools > Options > Folder Compare): say what "default" means.
        log(::openbc::i18n::t("folder.comparing_per_file_type",
                              matchpolicy::methodLabel(matchpolicy::methodFor(QString()))));
      } else {
        log(::openbc::i18n::t("folder.comparing_folder_structure_size_and_timestamp"));
      }
    } else {
      log(::openbc::i18n::t("folder.listing_folder", QString(left.isEmpty() ? "right" : "left"), QDir::toNativeSeparators(left.isEmpty() ? right : left)));
    }
    run_->start(left, right, leftProfile, leftRemote, rightProfile,
                rightRemote);
  }

  // Confirms (via the real openbc_vfs_stat FFI call, off the GUI thread)
  // whether each remote side resolves to a folder, and reports that plus
  // the current recursive-compare limitation. Local sides are reported
  // as "local" without a redundant re-check, since refresh() already
  // validated them with QFileInfo before either side could reach here.
  void reportRemoteFolderCheck(QString left, RemoteProfile leftProfile,
                               bool leftRemote, QString right,
                               RemoteProfile rightProfile, bool rightRemote) {
    log(::openbc::i18n::t("folder.recursive_comparison_against_a_remote_connection"));
    QPointer<FolderCompareViewer> self(this);
    QThreadPool::globalInstance()->start([self, left, leftProfile, leftRemote,
                                          right, rightProfile, rightRemote]() {
      auto describe = [](const QString &path, const RemoteProfile &profile,
                         bool remote) -> QString {
        if (!remote)
          return "local";
        QString error;
        const bool isDir = sharedVfsBridge().remoteIsDir(
            profile, remoteRelativePath(path, profile), &error);
        if (isDir)
          return "remote folder confirmed on " + profile.name;
        return "remote check failed on " + profile.name +
               (error.isEmpty() ? QString(" (not a folder)") : (": " + error));
      };
      const QString leftStatus = describe(left, leftProfile, leftRemote);
      const QString rightStatus = describe(right, rightProfile, rightRemote);
      QMetaObject::invokeMethod(
          qApp,
          [self, leftStatus, rightStatus]() {
            if (!self)
              return;
            self->log(::openbc::i18n::t("folder.left_right", leftStatus, rightStatus));
          },
          Qt::QueuedConnection);
    });
  }

private:
  void setFilterTexts(const FolderFilterPreset &preset) {
    includeFilesText_ = preset.includeFiles;
    excludeFilesText_ = preset.excludeFiles;
    includeFoldersText_ = preset.includeFolders;
    excludeFoldersText_ = preset.excludeFolders;
  }

  void editNameFilters() {
    QDialog dialog(this);
    dialog.setWindowTitle(::openbc::i18n::t("common.name_filters"));
    dialog.setMinimumWidth(720);
    auto *layout = new QVBoxLayout(&dialog);
    auto *grid = new QGridLayout;
    auto *includeFiles = new QPlainTextEdit(&dialog);
    auto *excludeFiles = new QPlainTextEdit(&dialog);
    auto *includeFolders = new QPlainTextEdit(&dialog);
    auto *excludeFolders = new QPlainTextEdit(&dialog);
    includeFiles->setPlainText(includeFilesText_);
    excludeFiles->setPlainText(excludeFilesText_);
    includeFolders->setPlainText(includeFoldersText_);
    excludeFolders->setPlainText(excludeFoldersText_);
    for (QPlainTextEdit *editor :
         {includeFiles, excludeFiles, includeFolders, excludeFolders})
      editor->setMinimumHeight(92);
    grid->addWidget(new QLabel(::openbc::i18n::t("folder.include_files")), 0, 0);
    grid->addWidget(new QLabel(::openbc::i18n::t("folder.exclude_files")), 0, 1);
    grid->addWidget(includeFiles, 1, 0);
    grid->addWidget(excludeFiles, 1, 1);
    grid->addWidget(new QLabel(::openbc::i18n::t("folder.include_folders")), 2, 0);
    grid->addWidget(new QLabel(::openbc::i18n::t("folder.exclude_folders")), 2, 1);
    grid->addWidget(includeFolders, 3, 0);
    grid->addWidget(excludeFolders, 3, 1);
    layout->addLayout(grid);
    auto *help = new QLabel(
        ::openbc::i18n::t("folder.one_mask_per_line_or_separated"));
    help->setWordWrap(true);
    layout->addWidget(help);

    auto *controls = new QHBoxLayout;
    auto *clear = new QPushButton(::openbc::i18n::t("common.clear"), &dialog);
    auto *loadPreset = new QComboBox(&dialog);
    loadPreset->addItem("Load preset...", QString());
    if (optionsStore_) {
      for (const FolderFilterPreset &preset :
           optionsStore_->options().folderFilterPresets)
        loadPreset->addItem(preset.name, preset.name);
    } else {
      loadPreset->setEnabled(false);
    }
    auto *addPreset = new QPushButton(::openbc::i18n::t("folder.add_to_presets"), &dialog);
    addPreset->setEnabled(optionsStore_ != nullptr);
    auto *savePreset = new QPushButton(::openbc::i18n::t("folder.save_preset"), &dialog);
    savePreset->setEnabled(false);
    controls->addWidget(clear);
    controls->addWidget(loadPreset);
    controls->addWidget(addPreset);
    controls->addWidget(savePreset);
    controls->addStretch(1);
    auto *apply = new QPushButton(::openbc::i18n::t("common.apply"), &dialog);
    auto *cancel = new QPushButton(::openbc::i18n::t("common.cancel"), &dialog);
    controls->addWidget(apply);
    controls->addWidget(cancel);
    layout->addLayout(controls);

    connect(clear, &QPushButton::clicked, &dialog, [=]() {
      includeFiles->clear();
      excludeFiles->clear();
      includeFolders->clear();
      excludeFolders->clear();
    });
    connect(loadPreset, QOverload<int>::of(&QComboBox::activated), &dialog,
            [this, loadPreset, includeFiles, excludeFiles, includeFolders,
             excludeFolders, savePreset](int index) {
              const QString presetName = loadPreset->itemData(index).toString();
              savePreset->setEnabled(false);
              if (presetName.isEmpty() || !optionsStore_)
                return;
              for (const FolderFilterPreset &preset :
                   optionsStore_->options().folderFilterPresets) {
                if (preset.name == presetName) {
                  includeFiles->setPlainText(preset.includeFiles);
                  excludeFiles->setPlainText(preset.excludeFiles);
                  includeFolders->setPlainText(preset.includeFolders);
                  excludeFolders->setPlainText(preset.excludeFolders);
                  savePreset->setEnabled(!preset.builtIn);
                  break;
                }
              }
            });
    connect(addPreset, &QPushButton::clicked, &dialog,
            [this, &dialog, loadPreset, savePreset, includeFiles, excludeFiles,
             includeFolders, excludeFolders]() {
      bool accepted = false;
      const QString name =
          QInputDialog::getText(&dialog, ::openbc::i18n::t("folder.add_filter_preset"), ::openbc::i18n::t("folder.name"),
                                QLineEdit::Normal, QString(), &accepted)
              .trimmed();
      if (!accepted)
        return;
      if (name.isEmpty()) {
        QMessageBox::warning(&dialog, ::openbc::i18n::t("common.folder_filters"),
                             ::openbc::i18n::t("common.enter_a_preset_name"));
        return;
      }
      AppOptions next = optionsStore_->options();
      for (const FolderFilterPreset &preset : next.folderFilterPresets) {
        if (preset.name.compare(name, Qt::CaseInsensitive) == 0) {
          QMessageBox::warning(&dialog, ::openbc::i18n::t("common.folder_filters"),
                               ::openbc::i18n::t("common.a_preset_with_that_name_already"));
          return;
        }
      }
      next.folderFilterPresets.append(
          {name, includeFiles->toPlainText(), excludeFiles->toPlainText(),
           includeFolders->toPlainText(), excludeFolders->toPlainText()});
      optionsStore_->commit(next);
      loadPreset->addItem(name, name);
      loadPreset->setCurrentIndex(loadPreset->count() - 1);
      savePreset->setEnabled(true);
            });
    connect(savePreset, &QPushButton::clicked, &dialog,
            [this, &dialog, loadPreset, includeFiles, excludeFiles,
             includeFolders, excludeFolders]() {
              const QString selectedName =
                  loadPreset->currentData().toString();
              if (selectedName.isEmpty() || !optionsStore_)
                return;
              AppOptions next = optionsStore_->options();
              auto preset = std::find_if(
                  next.folderFilterPresets.begin(),
                  next.folderFilterPresets.end(),
                  [&selectedName](const FolderFilterPreset& value) {
                    return value.name == selectedName;
                  });
              if (preset == next.folderFilterPresets.end()) {
                QMessageBox::warning(&dialog, ::openbc::i18n::t("common.folder_filters"),
                                     ::openbc::i18n::t("folder.the_selected_preset_no_longer_exists"));
                return;
              }
              if (preset->builtIn) {
                QMessageBox::warning(
                    &dialog, ::openbc::i18n::t("common.folder_filters"),
                    ::openbc::i18n::t("folder.built_in_presets_cannot_be_overwritten"));
                return;
              }
              preset->includeFiles = includeFiles->toPlainText();
              preset->excludeFiles = excludeFiles->toPlainText();
              preset->includeFolders = includeFolders->toPlainText();
              preset->excludeFolders = excludeFolders->toPlainText();
              optionsStore_->commit(next);
    });
    connect(apply, &QPushButton::clicked, &dialog, [&]() {
      includeFilesText_ = includeFiles->toPlainText();
      excludeFilesText_ = excludeFiles->toPlainText();
      includeFoldersText_ = includeFolders->toPlainText();
      excludeFoldersText_ = excludeFolders->toPlainText();
      filterCombo_->setEditText(includeFilesText_);
      dialog.accept();
    });
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted) {
      log(::openbc::i18n::t("folder.applied_name_filters"));
      refresh();
    }
  }

  // ---------------------------------------------------------------- actions
  void createActions() {
    using icons::Glyph;
    compareAction_ = new QAction(icons::glyph(Glyph::Compare), ::openbc::i18n::t("folder.compare"), this);
    compareAction_->setToolTip(::openbc::i18n::t("folder.compare_the_two_folders_again_recursive"));
    refreshAction_ = new QAction(icons::glyph(Glyph::Refresh), ::openbc::i18n::t("folder.refresh"), this);
    refreshAction_->setShortcut(QKeySequence(Qt::Key_F5));
    refreshAction_->setToolTip(::openbc::i18n::t("folder.refresh_f5"));
    swapAction_ = new QAction(icons::glyph(Glyph::Swap), ::openbc::i18n::t("folder.swap_sides"), this);
    swapAction_->setToolTip(::openbc::i18n::t("folder.swap_left_and_right_folders"));
    selectLeftAction_ = new QAction(icons::glyph(Glyph::FolderOpen),
                                    ::openbc::i18n::t("folder.select_left_folder"), this);
    selectRightAction_ = new QAction(icons::glyph(Glyph::FolderOpen),
                                     ::openbc::i18n::t("folder.select_right_folder"), this);

    struct Toggle {
      const char *text;
      const char *tip;
      QColor left;
      QColor right;
    };
    const Toggle toggles[kPairClassCount] = {
        {"Show identical", "Show items that are the same on both sides",
         color::same(), color::same()},
        {"Show left orphans", "Show items that exist only on the left",
         color::orphan(), QColor()},
        {"Show right orphans", "Show items that exist only on the right",
         QColor(), color::orphan()},
        {"Show left newer", "Show items that are newer on the left",
         color::newer(), color::older()},
        {"Show right newer", "Show items that are newer on the right",
         color::older(), color::newer()},
        {"Show different",
         "Show items with the same timestamp but different content",
         color::different(), color::different()},
    };
    for (int i = 0; i < kPairClassCount; ++i) {
      auto *action =
          new QAction(icons::dashIcon(toggles[i].left, toggles[i].right),
                      toggles[i].text, this);
      action->setToolTip(toggles[i].tip);
      action->setCheckable(true);
      action->setChecked(true);
      showActions_[i] = action;
    }

    createFilterAndCopyActions();

    expandAllAction_ =
        new QAction(icons::glyph(Glyph::ExpandAll), ::openbc::i18n::t("folder.expand_all"), this);
    expandAllAction_->setToolTip(::openbc::i18n::t("folder.expand_all_folders"));
    collapseAllAction_ =
        new QAction(icons::glyph(Glyph::CollapseAll), ::openbc::i18n::t("folder.collapse_all"), this);
    collapseAllAction_->setToolTip(::openbc::i18n::t("folder.collapse_all_folders"));

    contentsAction_ =
        new QAction(icons::glyph(Glyph::Contents), ::openbc::i18n::t("folder.compare_contents"), this);
    contentsAction_->setCheckable(true);
    contentsAction_->setToolTip(
        ::openbc::i18n::t("folder.compare_file_contents_byte_for_byte"));
    timestampsAction_ =
        new QAction(icons::glyph(Glyph::Timestamps), ::openbc::i18n::t("folder.ignore_timestamps"), this);
    timestampsAction_->setCheckable(true);
    timestampsAction_->setToolTip(::openbc::i18n::t("folder.ignore_modification_times_when_comparing"));
    archivesAction_ = new QAction(icons::glyph(Glyph::FolderOpen),
                                  ::openbc::i18n::t("folder.open_archives_as_folders"), this);
    archivesAction_->setCheckable(true);
    archivesAction_->setChecked(true); // before the toggled connection: no refresh at startup
    archivesAction_->setToolTip(
        ::openbc::i18n::t("folder.show_archives_zip_7z_rar_tar"));

    filterApplyAction_ =
        new QAction(icons::glyph(Glyph::Filter), ::openbc::i18n::t("folder.apply_filter"), this);
    filterApplyAction_->setToolTip(::openbc::i18n::t("folder.apply_the_file_filter"));
    filterClearAction_ =
        new QAction(icons::glyph(Glyph::FilterClear), ::openbc::i18n::t("folder.clear_filter"), this);
    filterClearAction_->setToolTip(::openbc::i18n::t("folder.show_all_files"));
    nameFiltersButton_ = new QPushButton(::openbc::i18n::t("folder.name_filters"), toolbar_);
    nameFiltersButton_->setToolTip(
        ::openbc::i18n::t("folder.configure_include_and_exclude_masks_for"));

    consoleAction_ = new QAction(::openbc::i18n::t("folder.toggle_console"), this);
    consoleAction_->setCheckable(true);
    consoleAction_->setChecked(true);
    editSelectionAction_ = new QAction(::openbc::i18n::t("folder.edit_selection"), this);
    findAction_ = new QAction(::openbc::i18n::t("common.find"), this);
    optionsAction_ = new QAction(::openbc::i18n::t("folder.comparison_options"), this);
  }

  // ------------------------------------------------- All / Diffs / Same / Minor / Rules / Copy
  // The six per-class toggles (showActions_) stay the single source of truth for what is visible
  // (View menu, applyViewFilter). The toolbar groups them into presets the way a classic folder
  // compare does: All, Diffs with a drop-down of variants, and Same.
  static constexpr int bit(PairClass c) { return 1 << static_cast<int>(c); }
  static constexpr int kAllMask = (1 << kPairClassCount) - 1;
  static constexpr int kDiffPresetCount = 10;

  void createFilterAndCopyActions() {
    using icons::Glyph;
    constexpr int kSame = bit(PairClass::Same);
    constexpr int kOrphanL = bit(PairClass::OrphanLeft);
    constexpr int kOrphanR = bit(PairClass::OrphanRight);
    constexpr int kNewerL = bit(PairClass::LeftNewer);
    constexpr int kNewerR = bit(PairClass::RightNewer);
    constexpr int kOrphans = kOrphanL | kOrphanR;

    allAction_ = new QAction(icons::glyph(Glyph::ShowAll), ::openbc::i18n::t("folder.filter_all"), this);
    allAction_->setCheckable(true);
    allAction_->setToolTip(::openbc::i18n::t("folder.filter_all_tip"));
    sameAction_ = new QAction(icons::dashIcon(color::same(), color::same()),
                              ::openbc::i18n::t("folder.filter_same"), this);
    sameAction_->setCheckable(true);
    sameAction_->setToolTip(::openbc::i18n::t("folder.filter_same_tip"));
    diffsAction_ = new QAction(icons::glyph(Glyph::ShowDiffs), ::openbc::i18n::t("folder.filter_diffs"), this);
    diffsAction_->setCheckable(true);
    diffsAction_->setToolTip(::openbc::i18n::t("folder.filter_diffs_tip"));

    struct Preset {
      const char *text;   // i18n keys (folder.diff_*), see messages.json
      const char *tip;
      int mask;
      QColor (*left)();    // colour providers, re-evaluated when the theme changes
      QColor (*right)();
      bool useGlyph;
    };
    const Preset presets[kDiffPresetCount] = {
        {"folder.diff_show_differences", "folder.diff_show_differences_tip", kAllMask & ~kSame, nullptr, nullptr, true},
        {"folder.diff_show_no_orphans", "folder.diff_show_no_orphans_tip", kAllMask & ~kOrphans,
         color::newer, color::older, false},
        {"folder.diff_show_differences_no_orphans", "folder.diff_show_differences_no_orphans_tip",
         kAllMask & ~kSame & ~kOrphans, color::different, color::different, false},
        {"folder.diff_show_orphans", "folder.diff_show_orphans_tip", kOrphans, color::orphan,
         color::orphan, false},
        {"folder.diff_show_left_newer", "folder.diff_show_left_newer_tip", kNewerL,
         color::newer, color::older, false},
        {"folder.diff_show_right_newer", "folder.diff_show_right_newer_tip", kNewerR,
         color::older, color::newer, false},
        {"folder.diff_show_left_newer_left_orphans", "folder.diff_show_left_newer_left_orphans_tip",
         kNewerL | kOrphanL, color::newer, color::orphan, false},
        {"folder.diff_show_right_newer_right_orphans",
         "folder.diff_show_right_newer_right_orphans_tip", kNewerR | kOrphanR,
         color::orphan, color::newer, false},
        {"folder.diff_show_left_orphans", "folder.diff_show_left_orphans_tip", kOrphanL,
         color::orphan, nullptr, false},
        {"folder.diff_show_right_orphans", "folder.diff_show_right_orphans_tip", kOrphanR, nullptr,
         color::orphan, false},
    };
    for (int i = 0; i < kDiffPresetCount; ++i) {
      const Preset &p = presets[i];
      auto *action = new QAction(
          p.useGlyph ? icons::glyph(Glyph::ShowDiffs) : icons::dashIcon(p.left ? p.left() : QColor(), p.right ? p.right() : QColor()),
          ::openbc::i18n::t(p.text), this);
      action->setToolTip(::openbc::i18n::t(p.tip));
      action->setCheckable(true);
      diffPresetActions_[i] = action;
      diffPresetMasks_[i] = p.mask;
      diffPresetColors_[i] = {p.left, p.right};
      diffPresetGlyph_[i] = p.useGlyph;
    }

    minorAction_ = new QAction(icons::glyph(Glyph::Minor), ::openbc::i18n::t("text.minor"), this);
    minorAction_->setCheckable(true);
    minorAction_->setToolTip(::openbc::i18n::t("folder.minor_tip"));
    rulesAction_ = new QAction(icons::glyph(Glyph::Rules), ::openbc::i18n::t("text.rules"), this);
    rulesAction_->setToolTip(::openbc::i18n::t("folder.rules_tip"));

    namespace mi = icons::menuicons;
    copyAction_ = new QAction(mi::copyArrow(true), ::openbc::i18n::t("folder.copy"), this);
    copyAction_->setToolTip(::openbc::i18n::t("folder.copy_tip"));
    copyToRightAction_ = new QAction(mi::copyArrow(true), ::openbc::i18n::t("folder.copy_to_right"), this);
    copyToLeftAction_ = new QAction(mi::copyArrow(false), ::openbc::i18n::t("folder.copy_to_left"), this);
    moveToRightAction_ = new QAction(mi::moveArrow(true), ::openbc::i18n::t("folder.move_to_right"), this);
    moveToLeftAction_ = new QAction(mi::moveArrow(false), ::openbc::i18n::t("folder.move_to_left"), this);
    copyToFolderAction_ =
        new QAction(mi::copyToFolder(), ::openbc::i18n::t("folder.copy_to_folder"), this);
    moveToFolderAction_ =
        new QAction(mi::moveToFolder(), ::openbc::i18n::t("folder.move_to_folder"), this);
  }

  // The dash icons capture colours when built, so rebuild them when the theme (palette) changes.
  void refreshThemeIcons() {
    if (!sameAction_) return;
    sameAction_->setIcon(icons::dashIcon(color::same(), color::same()));
    for (int i = 0; i < kDiffPresetCount; ++i) {
      if (!diffPresetActions_[i] || diffPresetGlyph_[i]) continue;
      const auto &fn = diffPresetColors_[i];
      diffPresetActions_[i]->setIcon(icons::dashIcon(fn.first ? fn.first() : QColor(), fn.second ? fn.second() : QColor()));
    }
  }

protected:
  void changeEvent(QEvent *event) override {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange) refreshThemeIcons();
  }

private:
  int viewMask() const {
    int mask = 0;
    for (int i = 0; i < kPairClassCount; ++i)
      if (showActions_[i]->isChecked())
        mask |= 1 << i;
    return mask;
  }

  // Sets all six class toggles at once with a single filter pass.
  void setViewMask(int mask) {
    for (int i = 0; i < kPairClassCount; ++i) {
      const QSignalBlocker blocker(showActions_[i]);
      showActions_[i]->setChecked((mask >> i) & 1);
    }
    applyViewFilter();
    syncFilterActions();
  }

  // Keeps the All / Diffs / Same buttons and the Diffs menu in step with the toggles.
  void syncFilterActions() {
    if (!allAction_)
      return;
    const int mask = viewMask();
    const auto setChecked = [](QAction *action, bool on) {
      const QSignalBlocker blocker(action);
      action->setChecked(on);
    };
    setChecked(allAction_, mask == kAllMask);
    setChecked(sameAction_, mask == bit(PairClass::Same));
    bool anyPreset = false;
    for (int i = 0; i < kDiffPresetCount; ++i) {
      const bool on = mask == diffPresetMasks_[i];
      setChecked(diffPresetActions_[i], on);
      anyPreset = anyPreset || on;
    }
    setChecked(diffsAction_, anyPreset);
  }

  QToolButton *makeSplitButton(QAction *defaultAction, QMenu *menu) {
    auto *button = new QToolButton(toolbar_);
    button->setDefaultAction(defaultAction);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::MenuButtonPopup);
    ::openbc::ui::toolbar::styleButton(button);   // labels + icon size follow the toolbar preference
    button->setAutoRaise(true);

    // Arrow strip: wider and the same height as a normal toolbar button.
    button->setStyleSheet(QStringLiteral(
        "QToolButton { padding-right: 18px; }"
        "QToolButton::menu-button { width: 18px; }"));
    button->setMinimumHeight(toolbar_->widgetForAction(compareAction_)
                                ? toolbar_->widgetForAction(compareAction_)->sizeHint().height()
                                : 0);
    return button;
  }


  class BigMenuIconStyle : public QProxyStyle {
    public:
      explicit BigMenuIconStyle(const QString &baseKey, int px = 20)
          : QProxyStyle(baseKey), px_(px) {}
      int pixelMetric(PixelMetric metric, const QStyleOption *option,
                      const QWidget *widget) const override {
        if (metric == PM_SmallIconSize)
          return px_;
        return QProxyStyle::pixelMetric(metric, option, widget);
      }
    private:
      int px_;
  };

  void addFilterAndCopyToolbarItems() {
    toolbar_->addAction(allAction_);
    auto *diffsMenu = new QMenu(toolbar_);
    diffsMenu->setStyle(new BigMenuIconStyle(QApplication::style()->objectName()));
    for (QAction *action : diffPresetActions_)
      diffsMenu->addAction(action);
    diffsButton_ = makeSplitButton(diffsAction_, diffsMenu);
    toolbar_->addWidget(diffsButton_);
    toolbar_->addAction(sameAction_);
    toolbar_->addAction(minorAction_);
    toolbar_->addAction(rulesAction_);
    toolbar_->addSeparator();
    auto *copyMenu = new QMenu(toolbar_);
    copyMenu->setStyle(new BigMenuIconStyle(QApplication::style()->objectName()));
    copyMenu->addAction(copyToRightAction_);
    copyMenu->addAction(copyToLeftAction_);
    copyMenu->addSeparator();
    copyMenu->addAction(moveToRightAction_);
    copyMenu->addAction(moveToLeftAction_);
    copyMenu->addSeparator();
    copyMenu->addAction(copyToFolderAction_);
    copyMenu->addAction(moveToFolderAction_);
    copyButton_ = makeSplitButton(copyAction_, copyMenu);
    toolbar_->addWidget(copyButton_);
  }

  void connectFilterAndCopySignals() {
    using QAct = QAction;
    connect(allAction_, &QAct::triggered, this, [this]() { setViewMask(kAllMask); });
    connect(sameAction_, &QAct::triggered, this,
            [this]() { setViewMask(bit(PairClass::Same)); });
    connect(diffsAction_, &QAct::triggered, this,
            [this]() { setViewMask(diffPresetMasks_[0]); });
    for (int i = 0; i < kDiffPresetCount; ++i) {
      connect(diffPresetActions_[i], &QAct::triggered, this,
              [this, i]() { setViewMask(diffPresetMasks_[i]); });
    }
    connect(minorAction_, &QAct::toggled, this, [this](bool) { applyViewFilter(); });
    connect(rulesAction_, &QAct::triggered, this, [this]() { openFileRules(); });
    connect(optionsAction_, &QAct::triggered, this, [this]() { openFileRules(); });

    connect(copyAction_, &QAct::triggered, this, [this]() { copyDefault(); });
    connect(copyToRightAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.copy_to_right"), leftTree_); });
    connect(copyToLeftAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.copy_to_left"), rightTree_); });
    connect(moveToRightAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.move_to_right"), leftTree_); });
    connect(moveToLeftAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.move_to_left"), rightTree_); });
    connect(copyToFolderAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.copy_to_folder"), selectedTree()); });
    connect(moveToFolderAction_, &QAct::triggered, this,
            [this]() { transferSelected(::openbc::i18n::t("folder.move_to_folder"), selectedTree()); });
    for (CompareTree *tree : {leftTree_, rightTree_})
      connect(tree, &QTreeWidget::itemSelectionChanged, this, [this]() { updateCopyEnabled(); });
    updateCopyEnabled();
    syncFilterActions();
  }

  // The tree whose selection a toolbar Copy acts on: the focused one if it has a selection,
  // otherwise whichever side has one (nullptr when nothing is selected).
  CompareTree *selectedTree() const {
    CompareTree *focused = activeTree();
    if (focused && !focused->selectedItems().isEmpty())
      return focused;
    if (!leftTree_->selectedItems().isEmpty())
      return leftTree_;
    if (!rightTree_->selectedItems().isEmpty())
      return rightTree_;
    return nullptr;
  }

  void updateCopyEnabled() {
    if (!copyAction_)
      return;
    const bool left = !leftTree_->selectedItems().isEmpty();
    const bool right = !rightTree_->selectedItems().isEmpty();
    copyAction_->setEnabled(left || right);
    copyToRightAction_->setEnabled(left);
    moveToRightAction_->setEnabled(left);
    copyToLeftAction_->setEnabled(right);
    moveToLeftAction_->setEnabled(right);
    copyToFolderAction_->setEnabled(left || right);
    moveToFolderAction_->setEnabled(left || right);
  }

  // The same operation as the context menu / Ctrl+R / Ctrl+L, on the selection of `tree`.
  void transferSelected(const QString &action, CompareTree *tree) {
    if (!tree || tree->selectedItems().isEmpty())
      return;
    QTreeWidgetItem *item =
        tree->currentItem() && tree->currentItem()->isSelected() ? tree->currentItem()
                                                                  : tree->selectedItems().first();
    const NodeContext ctx = makeContext(tree, item);
    if (!ctx.selection.isEmpty())
      activateNodeAction(ctx, action);
  }

  // Toolbar "Copy": from the side that has the selection to the other side.
  void copyDefault() {
    CompareTree *tree = selectedTree();
    if (!tree)
      return;
    transferSelected(tree == leftTree_ ? ::openbc::i18n::t("folder.copy_to_right")
                                       : ::openbc::i18n::t("folder.copy_to_left"),
                     tree);
  }

  void openFileRules() {
    if (!onOpenOptions) {
      log(QStringLiteral("File matching rules are edited in Tools > Options > Folder Compare"));
      return;
    }
    log(QStringLiteral("Opened file matching rules (Tools > Options > Folder Compare)"));
    if (onOpenOptions(QStringLiteral("Folder Compare")))
      refresh();
  }

  // "Minor" = a file pair whose only difference is the modification time (same size).
  static bool isTimestampOnlyDifference(const QTreeWidgetItem *left, const QTreeWidgetItem *right,
                                        int cls) {
    if (cls != static_cast<int>(PairClass::LeftNewer) &&
        cls != static_cast<int>(PairClass::RightNewer))
      return false;
    if (left->data(0, kIsDirRole).toBool() || right->data(0, kIsDirRole).toBool())
      return false;
    if (left->data(0, kPathRole).toString().isEmpty() ||
        right->data(0, kPathRole).toString().isEmpty())
      return false;
    return left->text(3) == right->text(3);
  }

  // --------------------------------------------------------------------- UI
  struct Pane {
    QWidget *panel = nullptr;
    QWidget *pathBar = nullptr;
    QWidget *footer = nullptr;
    PathSelector *selector = nullptr;
    QComboBox *path = nullptr;
    QToolButton *browse = nullptr;
    QToolButton *up = nullptr;
    CompareTree *tree = nullptr;
    QLabel *count = nullptr;
    QLabel *free = nullptr;
  };

  Pane makePane(const QString &side, QWidget *parent) {
    Pane pane;
    pane.panel = new QWidget(parent);
    auto *layout = new QVBoxLayout(pane.panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *pathBar = new QFrame(pane.panel);
    pathBar->setObjectName("pathBar");
    auto *pathLayout = new QHBoxLayout(pathBar);
    pathLayout->setContentsMargins(0, 1, 2, 1);
    pathLayout->setSpacing(0);
    pane.selector = new PathSelector(PathSelector::Mode::Folder, side, pathBar,
                                     /*showUp=*/true, "All files (*.*)",
                                     /*enableRemote=*/true, &sharedVfsBridge());
    pane.path = pane.selector->combo();
    pane.browse = pane.selector->browseButton();
    pane.up = pane.selector->upButton();
    pathLayout->addWidget(pane.selector, 1);

    pane.tree = new CompareTree(pane.panel);

    auto *footer = new QFrame(pane.panel);
    footer->setObjectName("footer");
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(0, 0, 0, 0);
    footerLayout->setSpacing(0);
    pane.count = new QLabel(footer);
    pane.free = new QLabel(footer);
    auto *divider = new QFrame(footer);
    divider->setObjectName("footerDivider");
    divider->setFixedWidth(1);
    footerLayout->addWidget(pane.count, 1);
    footerLayout->addWidget(divider);
    footerLayout->addWidget(pane.free, 1);

    layout->addWidget(pathBar);
    layout->addWidget(pane.tree, 1);
    layout->addWidget(footer);
    pane.pathBar = pathBar;
    pane.footer = footer;
    return pane;
  }

  // Blank column between the two panes (like Compare's centre strip).
  // Its top row lines up with the path bars and holds the "both folders up"
  // button; the rest is empty but matches the header / body / footer of the
  // trees so the three columns read as one continuous view.
  QWidget *makeGutter(const Pane &left, QWidget *parent) {
    using icons::Glyph;
    constexpr int kGutterWidth = 40;

    auto *gutter = new QWidget(parent);
    gutter->setFixedWidth(kGutterWidth);
    auto *layout = new QVBoxLayout(gutter);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *top = new QFrame(gutter);
    top->setObjectName("pathBar"); // same look as the path bars
    top->setFixedHeight(left.pathBar->sizeHint().height());
    auto *topLayout = new QHBoxLayout(top);
    topLayout->setContentsMargins(0, 1, 0, 1);
    topLayout->setSpacing(0);
    bothUp_ = new QToolButton(top);
    bothUp_->setIcon(icons::glyph(Glyph::FolderUp));
    bothUp_->setToolTip(::openbc::i18n::t("folder.go_to_parent_folder_on_both"));
    topLayout->addStretch(1);
    topLayout->addWidget(bothUp_);
    topLayout->addStretch(1);

    auto *header = new QFrame(gutter);
    header->setObjectName("gutterHeader");
    header->setFixedHeight(left.tree->header()->sizeHint().height());

    gutterStatus_ = new CompareStatusGutter(left.tree, gutter);

    auto *footer = new QFrame(gutter);
    footer->setObjectName("footer");
    footer->setFixedHeight(left.footer->sizeHint().height());

    layout->addWidget(top);
    layout->addWidget(header);
    layout->addWidget(gutterStatus_, 1);
    layout->addWidget(footer);
    return gutter;
  }

  void buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Toolbar directly under the tab strip: everything here acts on THIS tab.
    toolbar_ = new QToolBar(this);
    ::openbc::ui::toolbar::apply(toolbar_);   // same look as every other compare viewer; labels/size: Options > Appearance
    toolbar_->addAction(compareAction_);
    toolbar_->addAction(refreshAction_);
    toolbar_->addAction(swapAction_);
    toolbar_->addSeparator();
    addFilterAndCopyToolbarItems();
    toolbar_->addSeparator();
    toolbar_->addAction(expandAllAction_);
    toolbar_->addAction(collapseAllAction_);
    toolbar_->addSeparator();
    toolbar_->addAction(contentsAction_);
    toolbar_->addAction(timestampsAction_);
    toolbar_->addAction(archivesAction_);
    toolbar_->addSeparator();
    toolbar_->addWidget(new QLabel(::openbc::i18n::t("folder.compare_2"), toolbar_));
    modeCombo_ = new QComboBox(toolbar_);
    modeCombo_->addItems({"Folder structure", "Folder contents", "Text compare",
                          "Binary compare"});
    modeCombo_->setMinimumWidth(150);
    toolbar_->addWidget(modeCombo_);
    toolbar_->addSeparator();
    toolbar_->addWidget(new QLabel(::openbc::i18n::t("folder.filters"), toolbar_));
    filterCombo_ = new QComboBox(toolbar_);
    filterCombo_->setEditable(true);
    filterCombo_->setInsertPolicy(QComboBox::NoInsert);
    filterCombo_->setMinimumWidth(190);
    filterCombo_->addItem("*.*");
    filterCombo_->setToolTip(
        ::openbc::i18n::t("folder.quick_include_file_filter_use_name"));
    toolbar_->addWidget(filterCombo_);
    toolbar_->addWidget(nameFiltersButton_);
    toolbar_->addAction(filterApplyAction_);
    toolbar_->addAction(filterClearAction_);
    root->addWidget(toolbar_);

    Pane left = makePane("Left", nullptr);
    Pane right = makePane("Right", nullptr);
    leftSelector_ = left.selector;
    rightSelector_ = right.selector;
    leftPath_ = left.path;
    rightPath_ = right.path;
    leftBrowse_ = left.browse;
    rightBrowse_ = right.browse;
    leftUp_ = left.up;
    rightUp_ = right.up;

    // Browsing or going up inside the path row itself should behave
    // exactly like it always did: refresh the compare, and (browse
    // only, matching the old chooseFolder()) log which folder was
    // picked.
    leftSelector_->onBrowsed = [this](const QString &path) {
      refresh();
      log(::openbc::i18n::t("folder.left_resource_selected", path));
    };
    rightSelector_->onBrowsed = [this](const QString &path) {
      refresh();
      log(::openbc::i18n::t("folder.right_resource_selected", path));
    };
    leftSelector_->onWentUp = [this](const QString &) { refresh(); };
    rightSelector_->onWentUp = [this](const QString &) { refresh(); };
    leftTree_ = left.tree;
    rightTree_ = right.tree;
    leftCount_ = left.count;
    rightCount_ = right.count;
    leftFree_ = left.free;
    rightFree_ = right.free;
    configureColumnVisibility();

    auto *panes = new QSplitter(Qt::Horizontal, this);
    panes->setChildrenCollapsible(false);
    panes->addWidget(left.panel);
    panes->addWidget(makeGutter(left, panes));
    panes->addWidget(right.panel);
    panes->setStretchFactor(0, 1);
    panes->setStretchFactor(1, 0);
    panes->setStretchFactor(2, 1);
    panes->setSizes({550, 40, 550});
    panes->handle(2)->setEnabled(false); // one draggable divider is enough

    console_ = new QPlainTextEdit(this);
    console_->setObjectName("console");
    console_->setReadOnly(true);
    console_->setMaximumBlockCount(500);
    console_->setPlaceholderText(::openbc::i18n::t("folder.activity_log"));
    console_->setMinimumHeight(60);

    splitter_ = new QSplitter(Qt::Vertical, this);
    splitter_->setChildrenCollapsible(false);
    splitter_->addWidget(panes);
    splitter_->addWidget(console_);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 0);
    splitter_->setSizes({640, 130});
    root->addWidget(splitter_, 1);
  }

  // ---------------------------------------------------------------- signals
  void connectSignals() {
    using QAct = QAction;
    connect(compareAction_, &QAct::triggered, this, [this]() {
      log(::openbc::i18n::t("folder.comparing_folder_contents_recursively"));
      refresh();
    });
    connect(refreshAction_, &QAct::triggered, this, [this]() { refresh(); });
    connect(swapAction_, &QAct::triggered, this, [this]() {
      const QString oldLeft = leftText();
      setPath(leftPath_, rightText());
      setPath(rightPath_, oldLeft);
      refresh();
      log(::openbc::i18n::t("folder.left_and_right_resources_swapped"));
    });
    connect(selectLeftAction_, &QAct::triggered, this,
            [this]() { chooseFolder(leftSelector_, "left"); });
    connect(selectRightAction_, &QAct::triggered, this,
            [this]() { chooseFolder(rightSelector_, "right"); });
    connect(bothUp_, &QToolButton::clicked, this, [this]() { goUpBoth(); });
    connect(leftPath_->lineEdit(), &QLineEdit::returnPressed, this,
            [this]() { refresh(); });
    connect(rightPath_->lineEdit(), &QLineEdit::returnPressed, this,
            [this]() { refresh(); });
    connect(leftPath_, QOverload<int>::of(&QComboBox::activated), this,
            [this](int) { refresh(); });
    connect(rightPath_, QOverload<int>::of(&QComboBox::activated), this,
            [this](int) { refresh(); });

    // Compare mode <-> "compare contents" toggle stay in sync (per tab).
    connect(modeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
              const QSignalBlocker blocker(contentsAction_);
              contentsAction_->setChecked(index != 0);
              log(::openbc::i18n::t("folder.compare_mode", modeCombo_->itemText(index)));
              refresh();
            });
    connect(contentsAction_, &QAct::toggled, this, [this](bool checked) {
      const QSignalBlocker blocker(modeCombo_);
      if (checked && modeCombo_->currentIndex() == 0) {
        modeCombo_->setCurrentIndex(1);
      } else if (!checked) {
        modeCombo_->setCurrentIndex(0);
      }
      refresh();
    });
    connect(timestampsAction_, &QAct::toggled, this, [this](bool checked) {
      log(checked ? ::openbc::i18n::t("folder.ignoring_timestamps") : ::openbc::i18n::t("folder.timestamps_are_compared"));
      refresh();
    });
    connect(archivesAction_, &QAct::toggled, this, [this](bool checked) {
      log(checked ? ::openbc::i18n::t("folder.archives_open_as_folders") : ::openbc::i18n::t("folder.archives_are_plain_files"));
      refresh();
    });

    connect(filterApplyAction_, &QAct::triggered, this, [this]() {
      includeFilesText_ = filterCombo_->currentText();
      log(::openbc::i18n::t("folder.applied_filter", filterCombo_->currentText()));
      refresh();
    });
    connect(filterClearAction_, &QAct::triggered, this, [this]() {
      filterCombo_->setEditText("*.*");
      includeFilesText_ = "*.*";
      excludeFilesText_.clear();
      includeFoldersText_ = "*";
      excludeFoldersText_.clear();
      log(::openbc::i18n::t("folder.filter_cleared"));
      refresh();
    });
    connect(filterCombo_->lineEdit(), &QLineEdit::returnPressed, this,
            [this]() {
              includeFilesText_ = filterCombo_->currentText();
              refresh();
            });
    connect(filterCombo_, QOverload<int>::of(&QComboBox::activated), this,
            [this](int) {
              includeFilesText_ = filterCombo_->currentText();
              refresh();
            });
    connect(nameFiltersButton_, &QPushButton::clicked, this,
            [this]() { editNameFilters(); });

    for (auto *action : showActions_) {
      connect(action, &QAct::toggled, this,
              [this](bool) { applyViewFilter(); syncFilterActions(); });
    }
    connect(expandAllAction_, &QAct::triggered, this, [this]() {
      leftTree_->expandAll();
      rightTree_->expandAll();
    });
    connect(collapseAllAction_, &QAct::triggered, this, [this]() {
      leftTree_->collapseAll();
      rightTree_->collapseAll();
    });
    connect(consoleAction_, &QAct::toggled, this,
            [this](bool visible) { console_->setVisible(visible); });
    connect(editSelectionAction_, &QAct::triggered, this, [this]() {
      if (auto *tree = activeTree()) {
        renameSelected(tree);
      }
    });
    connect(findAction_, &QAct::triggered, this,
            [this]() { log(::openbc::i18n::t("folder.find_requested_in_current_folder_level")); });
    connectFilterAndCopySignals();

    connectTreePair(leftTree_, rightTree_, "left");
    connectTreePair(rightTree_, leftTree_, "right");
    connectScrollSync();

    // Keyboard equivalents of the context menu; like it they act on the whole selection.
    struct KeyAction {
      CompareTree *tree;
      QKeySequence keys;
      const char *action;
    };
    for (const KeyAction &entry :
         {KeyAction{leftTree_, QKeySequence(QKeySequence::Delete), "Delete..."},
          KeyAction{rightTree_, QKeySequence(QKeySequence::Delete), "Delete..."},
          KeyAction{leftTree_, QKeySequence(QStringLiteral("Ctrl+R")), "Copy to Right..."},
          KeyAction{rightTree_, QKeySequence(QStringLiteral("Ctrl+L")), "Copy to Left..."}}) {
      auto *shortcut = new QShortcut(entry.keys, entry.tree);
      shortcut->setContext(Qt::WidgetShortcut);
      connect(shortcut, &QShortcut::activated, this,
              [this, tree = entry.tree, action = QString::fromLatin1(entry.action)]() {
                const NodeContext ctx = makeContext(tree, tree->currentItem());
                if (!ctx.selection.isEmpty() && ctx.existsHere)
                  activateNodeAction(ctx, action);
              });
    }
    for (CompareTree *tree : {leftTree_, rightTree_}) {
      tree->setContextMenuPolicy(Qt::CustomContextMenu);
      connect(tree, &QWidget::customContextMenuRequested, this,
              [this, tree](const QPoint &pos) { showNodeMenu(tree, pos); });
      connect(tree, &QTreeWidget::itemChanged, this,
              [this, tree](QTreeWidgetItem *item, int column) {
                handleItemRenamed(tree, item, column);
              });
      connect(tree, &QTreeWidget::itemDoubleClicked, this,
              [this, tree](QTreeWidgetItem *item, int) {
                openTextCompare(tree, item);
              });
    }
  }

  // Double-clicking an archive file (zip, 7z, tar.gz, ...) opens it in place: both rows become
  // folder rows and the contents load lazily through the same path as any other folder, so you
  // keep exploring in this tree. Works for archives that compared equal and for archives nested
  // inside archives, which are not expanded automatically.
  bool expandArchiveRow(QTreeWidget *tree, QTreeWidgetItem *item) {
    if (!run_ || run_->cancelled.load() || !item)
      return false;
    QTreeWidget *other = tree == leftTree_ ? rightTree_ : leftTree_;
    QTreeWidgetItem *counterpart = pairedItem(item, other);
    auto isArchiveRow = [](const QTreeWidgetItem *row) {
      if (!row || row->data(0, kIsDirRole).toBool())
        return false;
      const QString path = row->data(0, kPathRole).toString();
      return !path.isEmpty() && archives::isArchiveName(QFileInfo(path).fileName());
    };
    if (!isArchiveRow(item) && !isArchiveRow(counterpart))
      return false;
    // A counterpart that is some other kind of file is left alone; loadFolderLevel then treats
    // the pair as mismatched, like a folder facing a file.
    for (QTreeWidgetItem *row : {item, counterpart}) {
      if (isArchiveRow(row))
        convertToFolderRow(row);
    }
    loadFolderLevel(tree, other, item);
    item->setExpanded(true);
    if (counterpart)
      counterpart->setExpanded(true);
    log(::openbc::i18n::t("folder.opened_archive", item->data(0, kPathRole).toString()));
    return true;
  }

  void openTextCompare(QTreeWidget *tree, QTreeWidgetItem *item) {
    if (!item || item->data(0, kIsDirRole).toBool()) {
      return;
    }
    if (archivesAction_->isChecked() && expandArchiveRow(tree, item)) {
      return;
    }
    const bool isLeft = tree == leftTree_;
    auto *otherTree = isLeft ? rightTree_ : leftTree_;
    auto *counterpart = pairedItem(item, otherTree);
    const QString leftPath = isLeft ? item->data(0, kPathRole).toString()
                             : counterpart
                                 ? counterpart->data(0, kPathRole).toString()
                                 : QString();
    const QString rightPath =
        isLeft ? counterpart ? counterpart->data(0, kPathRole).toString()
                             : QString()
               : item->data(0, kPathRole).toString();
    if (leftPath.isEmpty() && rightPath.isEmpty()) {
      return;
    }
    openTextComparePaths(leftPath, rightPath);
  }

  void openTextComparePaths(const QString &leftPath, const QString &rightPath) {
    if (shouldOpenAsPicture(leftPath, rightPath)) {
      openPictureComparePaths(leftPath, rightPath);
      return;
    }
    if (shouldOpenAsModel3d(leftPath, rightPath)) {
      openModel3dComparePaths(leftPath, rightPath);
      return;
    }
    if (shouldOpenAsViewer(onTableCompare, isTableComparePath, leftPath,
                           rightPath)) {
      openViewerComparePaths(leftPath, rightPath, "table",
                             &FolderCompareViewer::onTableCompare);
      return;
    }
    if (shouldOpenAsViewer(onRegistryCompare, isRegistryComparePath, leftPath,
                           rightPath)) {
      openViewerComparePaths(leftPath, rightPath, "registry",
                             &FolderCompareViewer::onRegistryCompare);
      return;
    }
    if (shouldOpenAsViewer(onMediaCompare, isMediaComparePath, leftPath,
                           rightPath)) {
      openViewerComparePaths(leftPath, rightPath, "media",
                             &FolderCompareViewer::onMediaCompare);
      return;
    }
    if (shouldOpenAsViewer(onBinaryCompare, isBinaryComparePath, leftPath,
                           rightPath)) {
      openViewerComparePaths(leftPath, rightPath, "binary",
                             &FolderCompareViewer::onBinaryCompare);
      return;
    }
    if (onTextCompare) {
      onTextCompare(leftPath, rightPath, QString(), QString());
    }
    log(::openbc::i18n::t("folder.opening_text_comparison", QDir::toNativeSeparators(leftPath), QDir::toNativeSeparators(rightPath)));
  }

  // Both present sides must be pictures (a.png vs a.txt still goes to the text
  // compare); a lone image on an orphan row counts as a picture too.
  bool shouldOpenAsPicture(const QString &leftPath,
                           const QString &rightPath) const {
    if (!onPictureCompare)
      return false;
    if (leftPath.isEmpty() && rightPath.isEmpty())
      return false;
    return (leftPath.isEmpty() || isPictureFilePath(leftPath)) &&
           (rightPath.isEmpty() || isPictureFilePath(rightPath));
  }

  // Same rule for 3D models: both present sides must be models (a.stl vs a.txt
  // stays a text compare); a lone model on an orphan row counts too.
  bool shouldOpenAsModel3d(const QString &leftPath,
                           const QString &rightPath) const {
    if (!onModel3dCompare)
      return false;
    if (leftPath.isEmpty() && rightPath.isEmpty())
      return false;
    return (leftPath.isEmpty() || looksLikeModel3dFile(leftPath)) &&
           (rightPath.isEmpty() || looksLikeModel3dFile(rightPath));
  }

  // Same rule as pictures / 3D: every present side must match `accepts`; a lone
  // file on an orphan row counts too. Mixed pairs (a.xlsx vs a.txt) stay a text
  // compare.
  bool shouldOpenAsViewer(const ViewerCallback &installed,
                          bool (*accepts)(const QString &),
                          const QString &leftPath,
                          const QString &rightPath) const {
    if (!installed)
      return false;
    if (leftPath.isEmpty() && rightPath.isEmpty())
      return false;
    return (leftPath.isEmpty() || accepts(leftPath)) &&
           (rightPath.isEmpty() || accepts(rightPath));
  }

  // Hex compare accepts any pair of files; remote files are downloaded like the
  // other viewers.
  void openHexComparePaths(const QString &leftPath, const QString &rightPath) {
    openViewerComparePaths(leftPath, rightPath, "hex",
                           &FolderCompareViewer::onHexCompare);
  }

  // Temp copies of remote files must outlive the viewer tab (its Reload
  // re-reads the file), so they are kept until the application exits.
  static std::vector<std::shared_ptr<QTemporaryDir>> &viewerTempDirs() {
    static std::vector<std::shared_ptr<QTemporaryDir>> dirs;
    return dirs;
  }

  void openPictureComparePaths(const QString &leftPath,
                               const QString &rightPath) {
    openViewerComparePaths(leftPath, rightPath, "picture",
                           &FolderCompareViewer::onPictureCompare);
  }

  void openModel3dComparePaths(const QString &leftPath,
                               const QString &rightPath) {
    openViewerComparePaths(leftPath, rightPath, "3D model",
                           &FolderCompareViewer::onModel3dCompare);
  }

  // The picture and 3D viewers load local files, so a remote file is first
  // copied to a temp file (off the GUI thread); local files are handed over
  // directly. `callback` is the session member that opens the viewer tab.
  void openViewerComparePaths(const QString &leftPath, const QString &rightPath,
                              const QString &what,
                              ViewerCallback FolderCompareViewer::*callback) {
    RemoteProfile leftProfile;
    RemoteProfile rightProfile;
    const bool leftRemote =
        !leftPath.isEmpty() &&
        RemoteProfileStore::findProfileForPath(leftPath, &leftProfile);
    const bool rightRemote =
        !rightPath.isEmpty() &&
        RemoteProfileStore::findProfileForPath(rightPath, &rightProfile);
    log(::openbc::i18n::t("folder.opening_comparison", what, QDir::toNativeSeparators(leftPath), QDir::toNativeSeparators(rightPath)));
    // Files inside archives are copied to a temp file like remote ones: the viewers need a real
    // file on disk.
    const bool leftVirtual =
        !leftRemote && !leftPath.isEmpty() && archives::isVirtual(leftPath);
    const bool rightVirtual =
        !rightRemote && !rightPath.isEmpty() && archives::isVirtual(rightPath);
    if (!leftRemote && !rightRemote && !leftVirtual && !rightVirtual) {
      if (const auto &open = this->*callback)
        open(leftPath, rightPath);
      return;
    }

    auto tempDir = std::make_shared<QTemporaryDir>();
    if (!tempDir->isValid()) {
      log(::openbc::i18n::t("folder.could_not_create_a_temporary_folder"));
      return;
    }
    const QString root = tempDir->path();
    QPointer<FolderCompareViewer> self(this);
    auto *task = QRunnable::create([self, callback, tempDir, root, leftPath,
                                    rightPath, leftRemote, leftProfile,
                                    rightRemote, rightProfile]() {
      QString error;
      auto fetch = [&](const QString &path, bool remote,
                       const RemoteProfile &profile, const QString &sub,
                       QString *local) {
        *local = path;
        const bool virt = !remote && archives::isVirtual(path);
        if (path.isEmpty() || (!remote && !virt))
          return true;
        QByteArray bytes;
        const bool read =
            remote ? sharedVfsBridge().remoteReadFile(
                         profile, remoteRelativePath(path, profile), &bytes,
                         &error)
                   : sharedVfsBridge().localReadFile(path, &bytes, &error);
        if (!read) {
          error = "Could not download " + path + " (" + error + ")";
          return false;
        }
        QDir().mkpath(root + '/' + sub);
        const QString target =
            root + '/' + sub + '/' + QFileInfo(path).fileName();
        QFile out(target);
        if (!out.open(QIODevice::WriteOnly) ||
            out.write(bytes) != bytes.size()) {
          error = "Could not write " + target;
          return false;
        }
        *local = target;
        return true;
      };
      QString localLeft;
      QString localRight;
      const bool ok =
          fetch(leftPath, leftRemote, leftProfile, "left", &localLeft) &&
          fetch(rightPath, rightRemote, rightProfile, "right", &localRight);
      QMetaObject::invokeMethod(
          qApp,
          [self, callback, tempDir, localLeft, localRight, ok, error]() {
            if (!self)
              return;
            if (!ok) {
              self->log(error);
              return;
            }
            viewerTempDirs().push_back(tempDir);
            if (const auto &open = self.data()->*callback)
              open(localLeft, localRight);
          },
          Qt::QueuedConnection);
    });
    task->setAutoDelete(true);
    QThreadPool::globalInstance()->start(task);
  }

  void loadFolderLevel(QTreeWidget *tree, QTreeWidget *other,
                       QTreeWidgetItem *item) {
    if (!run_ || run_->cancelled.load() || !item ||
        item->data(0, kChildrenLoadedRole).toBool())
      return;
    auto *counterpart = pairedItem(item, other);
    const bool isLeft = tree == leftTree_;
    auto *leftItem = isLeft ? item : counterpart;
    auto *rightItem = isLeft ? counterpart : item;
    const bool leftFolder = leftItem && leftItem->data(0, kIsDirRole).toBool();
    const bool rightFolder =
        rightItem && rightItem->data(0, kIsDirRole).toBool();
    if (!leftFolder && !rightFolder)
      return;
    item->setData(0, kChildrenLoadedRole, true);
    if (counterpart)
      counterpart->setData(0, kChildrenLoadedRole, true);
    const QString leftPath =
        leftFolder ? leftItem->data(0, kPathRole).toString() : QString();
    const QString rightPath =
        rightFolder ? rightItem->data(0, kPathRole).toString() : QString();
    const bool mismatched = leftItem && rightItem &&
                            leftItem->data(0, kPathRole).toString().size() &&
                            rightItem->data(0, kPathRole).toString().size() &&
                            leftFolder != rightFolder;
    run_->scheduleFolder(leftPath, rightPath, leftItem, rightItem, nullptr,
                         mismatched);
  }

  // Expanding / collapsing / selecting a row on one side mirrors on the other.
  void connectTreePair(QTreeWidget *tree, QTreeWidget *other,
                       const QString &side) {
    connect(tree->selectionModel(), &QItemSelectionModel::selectionChanged,
            this,
            [tree, other](const QItemSelection &selected,
                          const QItemSelection &deselected) {
              const QSignalBlocker blocker(other);
              auto mirrorSelection =
                  [tree, other](const QItemSelection &selection, bool select) {
                    QSet<QTreeWidgetItem *> changedItems;
                    for (const QModelIndex &index : selection.indexes()) {
                      if (index.column() == 0) {
                        if (auto *item = tree->itemFromIndex(index))
                          changedItems.insert(item);
                      }
                    }
                    for (auto *item : changedItems) {
                      if (auto *counterpart = pairedItem(item, other))
                        counterpart->setSelected(select);
                    }
                  };
              mirrorSelection(deselected, false);
              mirrorSelection(selected, true);
            });
    connect(tree, &QTreeWidget::itemExpanded, this,
            [this, tree, other, side](QTreeWidgetItem *item) {
              if (auto *counterpart = pairedItem(item, other)) {
                const QSignalBlocker blocker(other);
                counterpart->setExpanded(true);
              }
              loadFolderLevel(tree, other, item);
              if (item->data(0, kIsDirRole).toBool()) {
                log(::openbc::i18n::t("folder.expanded_folder", side, item->data(0, kPathRole).toString()));
              }
            });
    connect(tree, &QTreeWidget::itemCollapsed, this,
            [other](QTreeWidgetItem *item) {
              if (auto *counterpart = pairedItem(item, other)) {
                const QSignalBlocker blocker(other);
                counterpart->setExpanded(false);
              }
            });
    connect(tree, &QTreeWidget::currentItemChanged, this,
            [other](QTreeWidgetItem *current, QTreeWidgetItem *) {
              if (auto *counterpart = pairedItem(current, other)) {
                const QSignalBlocker blocker(other);
                // NoUpdate keeps the other tree's (mirrored) multi-selection intact; the
                // default ClearAndSelect would collapse it to this single row.
                other->setCurrentItem(counterpart, 0,
                                      QItemSelectionModel::NoUpdate);
              }
            });
  }

  static QStringList folderColumnNames() {
    return {"name", "status", "extension", "size", "modified", "attributes"};
  }

  static QStringList folderColumnLabels() {
    return {"Name", "Status", "Ext", "Size", "Modified", "Attributes"};
  }

  void configureColumnVisibility() {
    for (CompareTree *tree : {leftTree_, rightTree_}) {
      tree->header()->setContextMenuPolicy(Qt::CustomContextMenu);
      connect(tree->header(), &QWidget::customContextMenuRequested, this,
              [this, tree](const QPoint &pos) { showColumnMenu(tree, pos); });
    }

    const QStringList names = folderColumnNames();
    for (int column = 0; column < names.size(); ++column) {
      const bool visible =
          !preferences_ ||
          preferences_->value("folder/columns/" + names[column], true).toBool();
      setColumnVisible(column, visible, false);
    }
  }

  void setColumnVisible(int column, bool visible, bool persist) {
    const int visibleCount = leftTree_->header()->count() -
                             leftTree_->header()->hiddenSectionCount();
    if (!visible && visibleCount == 1) {
      return;
    }
    leftTree_->setColumnHidden(column, !visible);
    rightTree_->setColumnHidden(column, !visible);
    if (persist && preferences_) {
      const QStringList names = folderColumnNames();
      preferences_->setValue("folder/columns/" + names[column], visible);
    }
  }

  void showColumnMenu(CompareTree *tree, const QPoint &pos) {
    QMenu menu(tree->header());
    const QStringList labels = folderColumnLabels();
    const int visibleCount =
        tree->header()->count() - tree->header()->hiddenSectionCount();
    for (int column = 0; column < labels.size(); ++column) {
      auto *action = menu.addAction(labels[column]);
      action->setCheckable(true);
      action->setChecked(!tree->isColumnHidden(column));
      action->setEnabled(action->isChecked() || visibleCount > 1);
      connect(action, &QAction::triggered, this, [this, column](bool visible) {
        setColumnVisible(column, visible, true);
      });
    }
    menu.exec(tree->header()->viewport()->mapToGlobal(pos));
  }

  // ------------------------------------------------- node context menu
  // Right-click on a file or folder row. Every entry only logs for now; the
  // layout follows Compare (folders get a few extra entries, files get
  // "File Compare Report...").
  void showNodeMenu(CompareTree *tree, const QPoint &pos) {
    QTreeWidgetItem *item = tree->itemAt(pos);
    if (item && !item->isSelected()) {
      // Right-click on an unselected row selects just that row; on a selected row the whole
      // selection is kept so the menu acts on all of it.
      tree->clearSelection();
      item->setSelected(true);
    }
    if (item)
      tree->setCurrentItem(item, 0, QItemSelectionModel::NoUpdate);
    NodeContext ctx = makeContext(tree, item);

    QMenu menu(tree);
    if (ctx.selection.size() > 1) {
      QAction *header = menu.addAction(
          ::openbc::i18n::t("folder.n_items_selected", ctx.selection.size()));
      header->setEnabled(false);
      menu.addSeparator();
    }
    buildNodeMenu(menu, ctx);
    menu.exec(tree->viewport()->mapToGlobal(pos));
  }

  // Describes one row (and its counterpart) as plain strings.
  NodeContext::SelectedNode describeRow(CompareTree *tree,
                                        QTreeWidgetItem *row) const {
    const bool isLeft = tree == leftTree_;
    QTreeWidgetItem *peer = pairedItem(row, isLeft ? rightTree_ : leftTree_);
    NodeContext::SelectedNode node;
    node.path = row->data(0, kPathRole).toString();
    node.otherPath = peer ? peer->data(0, kPathRole).toString() : QString();
    node.isDir = row->data(0, kIsDirRole).toBool() ||
                 (peer && peer->data(0, kIsDirRole).toBool());
    const QString ownParent =
        row->parent() ? row->parent()->data(0, kPathRole).toString()
                      : pathText(isLeft ? leftPath_ : rightPath_);
    const QString peerParent =
        peer && peer->parent()
            ? peer->parent()->data(0, kPathRole).toString()
            : pathText(isLeft ? rightPath_ : leftPath_);
    node.leftParentPath = isLeft ? ownParent : peerParent;
    node.rightParentPath = isLeft ? peerParent : ownParent;
    return node;
  }

  // The context for `item` of `tree` (null = empty space), including every selected row.
  NodeContext makeContext(CompareTree *tree, QTreeWidgetItem *item) const {
    const bool isLeft = tree == leftTree_;
    QTreeWidgetItem *counterpart =
        item ? pairedItem(item, isLeft ? rightTree_ : leftTree_) : nullptr;

    NodeContext ctx;
    ctx.side = isLeft ? Side::Left : Side::Right;
    if (item) {
      for (QTreeWidgetItem *row : tree->selectedItems()) {
        const auto node = describeRow(tree, row);
        if (!node.path.isEmpty() || !node.otherPath.isEmpty())
          ctx.selection.append(node);
      }
      ctx.path = item->data(0, kPathRole).toString();
      ctx.existsHere = !ctx.path.isEmpty();
      ctx.otherPath =
          counterpart ? counterpart->data(0, kPathRole).toString() : QString();
      // A placeholder row has no data of its own; its counterpart knows the
      // kind.
      ctx.isDir = item->data(0, kIsDirRole).toBool() ||
                  (counterpart && counterpart->data(0, kIsDirRole).toBool());
      ctx.parentPath = item->parent()
                           ? item->parent()->data(0, kPathRole).toString()
                           : pathText(isLeft ? leftPath_ : rightPath_);
      ctx.leftParentPath =
          isLeft ? ctx.parentPath
          : counterpart && counterpart->parent()
              ? counterpart->parent()->data(0, kPathRole).toString()
              : pathText(leftPath_);
      ctx.rightParentPath =
          isLeft ? counterpart && counterpart->parent()
                       ? counterpart->parent()->data(0, kPathRole).toString()
                       : pathText(rightPath_)
                 : ctx.parentPath;
      if (ctx.selection.isEmpty())
        ctx.selection.append(describeRow(tree, item));
    } else {
      ctx.isDir = true;
      ctx.parentPath = pathText(isLeft ? leftPath_ : rightPath_);
      ctx.leftParentPath = pathText(leftPath_);
      ctx.rightParentPath = pathText(rightPath_);
    }
    return ctx;
  }

  // Selected rows an action should act on: the whole selection, without rows nested inside
  // another selected folder (copying / deleting both would do the work twice). `pathOf` picks
  // the path that decides nesting, normally the side the action reads from.
  template <typename PathOf>
  static QList<NodeContext::SelectedNode>
  withoutNested(const QList<NodeContext::SelectedNode> &nodes, PathOf pathOf) {
    QStringList roots;
    for (const auto &node : nodes) {
      const QString path = QDir::fromNativeSeparators(pathOf(node));
      if (!path.isEmpty() && node.isDir)
        roots << path;
    }
    QList<NodeContext::SelectedNode> out;
    for (const auto &node : nodes) {
      const QString path = QDir::fromNativeSeparators(pathOf(node));
      bool nested = false;
      for (const QString &root : roots) {
        if (path.size() > root.size() && path.startsWith(root) &&
            path.at(root.size()) == QLatin1Char('/')) {
          nested = true;
          break;
        }
      }
      if (!nested)
        out.append(node);
    }
    return out;
  }

  // Up to `limit` entries, one per line, then "... and N more".
  static QString listPreview(const QStringList &paths, int limit = 10) {
    QString text = paths.mid(0, limit).join(QLatin1Char('\n'));
    if (paths.size() > limit)
      text += QLatin1Char('\n') +
              ::openbc::i18n::t("folder.and_n_more", paths.size() - limit);
    return text;
  }

  CompareTree *treeFor(Side side) const {
    return side == Side::Left ? leftTree_ : rightTree_;
  }

  CompareTree *activeTree() const {
    if (leftTree_->hasFocus())
      return leftTree_;
    if (rightTree_->hasFocus())
      return rightTree_;
    return leftTree_->currentItem() ? leftTree_ : rightTree_;
  }

  void renameSelected(CompareTree *tree) {
    if (!tree)
      return;
    auto *item = tree->currentItem();
    if (!item || item->data(0, kPathRole).toString().isEmpty())
      return;
    tree->scrollToItem(item);
    tree->editItem(item, 0);
  }

  static QTreeWidgetItem *findPath(QTreeWidget *tree, const QString &path) {
    if (!tree || path.isEmpty())
      return nullptr;
    std::function<QTreeWidgetItem *(QTreeWidgetItem *)> visit =
        [&](QTreeWidgetItem *item) {
          if (item->data(0, kPathRole).toString() == path)
            return item;
          for (int i = 0; i < item->childCount(); ++i) {
            if (auto *found = visit(item->child(i)))
              return found;
          }
          return static_cast<QTreeWidgetItem *>(nullptr);
        };
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
      if (auto *found = visit(tree->topLevelItem(i)))
        return found;
    }
    return nullptr;
  }

  static QString parentPathFor(const QString &path) {
    RemoteProfile profile;
    if (RemoteProfileStore::findProfileForPath(path, &profile)) {
      const QString root = profile.displayAddress() + "/";
      const QString relative = path.mid(root.size());
      const int separator = relative.lastIndexOf('/');
      return separator < 0 ? root : root + relative.left(separator);
    }
    return QFileInfo(path).absolutePath();
  }

  static void rememberExpandedPaths(QTreeWidget *tree, QSet<QString> &paths) {
    std::function<void(QTreeWidgetItem *)> visit = [&](QTreeWidgetItem *item) {
      if (item->isExpanded()) {
        paths.insert(item->data(0, kPathRole).toString());
      }
      for (int index = 0; index < item->childCount(); ++index) {
        visit(item->child(index));
      }
    };
    for (int index = 0; index < tree->topLevelItemCount(); ++index) {
      visit(tree->topLevelItem(index));
    }
  }

  void focusPendingEdit() {
    if (pendingEditPath_.isEmpty() || !pendingEditTree_)
      return;
    auto *item = findPath(pendingEditTree_, pendingEditPath_);
    if (!item) {
      QString ancestorPath = parentPathFor(pendingEditPath_);
      while (!ancestorPath.isEmpty() && !item) {
        item = findPath(pendingEditTree_, ancestorPath);
        if (!item)
          ancestorPath = parentPathFor(ancestorPath);
      }
      if (item && item->data(0, kIsDirRole).toBool()) {
        auto *other = pendingEditTree_ == leftTree_ ? rightTree_ : leftTree_;
        item->setExpanded(true);
        loadFolderLevel(pendingEditTree_, other, item);
      }
      return;
    }
    const QString path = pendingEditPath_;
    pendingEditPath_.clear();
    pendingEditTree_->clearFocus();
    pendingEditTree_->setCurrentItem(item);
    pendingEditTree_->scrollToItem(item);
    QTimer::singleShot(0, this, [this, item]() {
      if (item->treeWidget())
        item->treeWidget()->editItem(item, 0);
    });
    log(::openbc::i18n::t("folder.created", QDir::toNativeSeparators(path)));
  }

  void handleItemRenamed(CompareTree *tree, QTreeWidgetItem *item, int column) {
    if (column != 0 || !item)
      return;
    const QString oldPath = item->data(0, kPathRole).toString();
    const QString newName = item->text(0).trimmed();
    const int separator = oldPath.lastIndexOf('/');
    const QString oldName = oldPath.mid(separator + 1);
    if (oldPath.isEmpty() || newName.isEmpty() || newName.contains('/') ||
        newName.contains('\\') || oldName == newName) {
      if (!oldPath.isEmpty() && item->text(0) != oldName) {
        const QSignalBlocker blocker(tree);
        item->setText(0, oldName);
      }
      return;
    }
    RemoteProfile remoteProfile;
    const bool remote =
        RemoteProfileStore::findProfileForPath(oldPath, &remoteProfile);
    const QString newPath =
        ComparisonRun::childPath(parentPathFor(oldPath), newName);
    const QPointer<FolderCompareViewer> self(this);
    const QPointer<CompareTree> guardedTree(tree);
    QThreadPool::globalInstance()->start([self, guardedTree, oldPath, newPath,
                                          remoteProfile, remote]() {
      QString error;
      const bool renamed = sharedVfsBridge().renameEntry(
          oldPath, newPath, remoteProfile, remote, &error);
      QMetaObject::invokeMethod(
          qApp,
          [self, guardedTree, oldPath, newPath, renamed, error]() {
            if (!self)
              return;
            if (!renamed) {
              if (guardedTree) {
                if (auto *current = findPath(guardedTree, oldPath)) {
                  const QSignalBlocker blocker(guardedTree);
                  current->setText(0,
                                   oldPath.mid(oldPath.lastIndexOf('/') + 1));
                }
              }
              QMessageBox::warning(
                  self.data(), ::openbc::i18n::t("folder.rename_failed"),
                  error.isEmpty()
                      ? ::openbc::i18n::t("folder.could_not_rename_the_entry")
                      : error);
              return;
            }
            self->refresh();
            self->log(::openbc::i18n::t("folder.renamed_to", oldPath, newPath));
          },
          Qt::QueuedConnection);
    });
  }

  void createEntry(const NodeContext &ctx, bool directory) {
    const QString targetParent =
        ctx.existsHere && ctx.isDir ? ctx.path : ctx.parentPath;
    RemoteProfile remoteProfile;
    const bool isRemote =
        RemoteProfileStore::findProfileForPath(targetParent, &remoteProfile);
    const QString parent =
        isRemote ? targetParent : QDir::cleanPath(targetParent);
    if (parent.isEmpty())
      return;
    if (isRemote) {
      const QString remoteParent = remoteRelativePath(parent, remoteProfile);
      const QString base = directory ? "New Folder" : "New File";
      const QPointer<FolderCompareViewer> self(this);
      QThreadPool::globalInstance()->start([self, ctx, parent, remoteParent,
                                            remoteProfile, directory, base]() {
        QList<RemoteEntry> entries;
        QString error;
        bool created = sharedVfsBridge().remoteListDirectory(
            remoteProfile, remoteParent, &entries, &error);
        QSet<QString> names;
        for (const RemoteEntry &entry : entries)
          names.insert(entry.name);
        QString name = base;
        int suffix = 2;
        while (created && names.contains(name)) {
          name = base + " " + QString::number(suffix++);
        }
        const QString remotePath = remoteParent.isEmpty() ? name
                                   : remoteParent.endsWith('/')
                                       ? remoteParent + name
                                       : remoteParent + '/' + name;
        if (created) {
          created = directory
                        ? sharedVfsBridge().remoteCreateDirectory(
                              remoteProfile, remotePath, &error)
                        : sharedVfsBridge().remoteWriteFile(
                              remoteProfile, remotePath, QByteArray(), &error);
        }
        const QString displayPath = ComparisonRun::childPath(parent, name);
        QMetaObject::invokeMethod(
            qApp,
            [self, ctx, directory, displayPath, created, error]() {
              if (!self)
                return;
              if (!created) {
                QMessageBox::warning(
                    self.data(), ::openbc::i18n::t("folder.create_failed"),
                    error.isEmpty()
                        ? ::openbc::i18n::t("folder.could_not_create_the_entry")
                        : error);
                return;
              }
              self->pendingEditTree_ = self->treeFor(ctx.side);
              self->pendingEditPath_ = displayPath;
              self->refresh();
            },
            Qt::QueuedConnection);
      });
      return;
    }
    const QString base = directory ? "New Folder" : "New File";
    const QPointer<FolderCompareViewer> self(this);
    QThreadPool::globalInstance()->start([self, ctx, parent, directory,
                                          base]() {
      QString name = base;
      int suffix = 2;
      while (QFileInfo::exists(QDir(parent).filePath(name)))
        name = base + " " + QString::number(suffix++);
      const QString path = QDir(parent).filePath(name);
      QString error;
      const bool created =
          directory ? sharedVfsBridge().createDirectory(path, RemoteProfile(),
                                                        false, &error)
                    : sharedVfsBridge().writeFile(path, RemoteProfile(), false,
                                                  QByteArray(), &error);
      QMetaObject::invokeMethod(
          qApp,
          [self, ctx, path, created, error]() {
            if (!self)
              return;
            if (!created) {
              QMessageBox::warning(
                  self, ::openbc::i18n::t("folder.create_failed"),
                  error.isEmpty()
                      ? ::openbc::i18n::t("folder.could_not_create_the_entry")
                      : error);
              return;
            }
            self->pendingEditTree_ = self->treeFor(ctx.side);
            self->pendingEditPath_ = path;
            self->refresh();
          },
          Qt::QueuedConnection);
    });
  }

  void compareFolderNode(const NodeContext &ctx) {
    const QString leftPath = ctx.side == Side::Left ? ctx.path : ctx.otherPath;
    const QString rightPath =
        ctx.side == Side::Right ? ctx.path : ctx.otherPath;
    if (leftPath.isEmpty() || rightPath.isEmpty()) {
      QMessageBox::information(this, ::openbc::i18n::t("folder.folder_comparison"),
                               ::openbc::i18n::t("folder.a_matching_folder_is_missing_on"));
      return;
    }
    if (onNewFolderCompare)
      onNewFolderCompare(leftPath, rightPath);
  }

  void compareNodeFiles(const NodeContext &ctx, bool showReport,
                        const QString &comparisonPath = {}) {
    if (ctx.isDir) {
      QMessageBox::information(this, ::openbc::i18n::t("folder.file_comparison"),
                               ::openbc::i18n::t("folder.select_a_file_to_compare_its"));
      return;
    }
    const bool updateRows = comparisonPath.isEmpty();
    const QString otherPath =
        comparisonPath.isEmpty() ? ctx.otherPath : comparisonPath;
    const QString leftPath = ctx.side == Side::Left ? ctx.path : otherPath;
    const QString rightPath = ctx.side == Side::Right ? ctx.path : otherPath;
    if (leftPath.isEmpty() || rightPath.isEmpty()) {
      QMessageBox::information(this, ::openbc::i18n::t("folder.file_comparison"),
                               ::openbc::i18n::t("folder.a_file_is_missing_on_one"));
      return;
    }
    auto comparisonRun = run_;
    if (!comparisonRun) {
      QMessageBox::warning(this, ::openbc::i18n::t("folder.file_comparison"),
                           ::openbc::i18n::t("folder.refresh_the_folder_comparison_first"));
      return;
    }
    RemoteProfile leftProfile, rightProfile;
    const bool leftRemote =
        RemoteProfileStore::findProfileForPath(leftPath, &leftProfile);
    const bool rightRemote =
        RemoteProfileStore::findProfileForPath(rightPath, &rightProfile);
    int leftRevision = 0;
    int rightRevision = 0;
    if (updateRows) {
      if (auto *item = findPath(leftTree_, leftPath)) {
        leftRevision = item->data(0, kCompareRevisionRole).toInt() + 1;
        item->setData(0, kCompareRevisionRole, leftRevision);
      }
      if (auto *item = findPath(rightTree_, rightPath)) {
        rightRevision = item->data(0, kCompareRevisionRole).toInt() + 1;
        item->setData(0, kCompareRevisionRole, rightRevision);
      }
    }
    const QPointer<FolderCompareViewer> self(this);
    comparisonRun->pool.start(QRunnable::create(
        [self, comparisonRun, leftPath, rightPath, leftProfile, rightProfile,
         leftRemote, rightRemote, showReport, updateRows, leftRevision,
         rightRevision]() {
          bool equal = false;
          QString error;
          const bool compared = sharedVfsBridge().compareFiles(
              leftPath, leftProfile, leftRemote, rightPath, rightProfile,
              rightRemote, &equal, &error);
          QMetaObject::invokeMethod(
              qApp,
              [self, comparisonRun, leftPath, rightPath, compared, equal, error,
               showReport, updateRows, leftRevision, rightRevision]() {
                if (!self || comparisonRun->cancelled.load())
                  return;
                if (!compared) {
                  QMessageBox::warning(
                      self, ::openbc::i18n::t("folder.file_comparison"),
                      error.isEmpty()
                          ? ::openbc::i18n::t("folder.could_not_compare_the_files")
                          : error);
                  return;
                }
                const RowStatus status =
                    equal ? RowStatus::Equal : RowStatus::Different;
                const PairClass pairClass =
                    equal ? PairClass::Same : PairClass::Different;
                if (updateRows) {
                  for (auto *tree : {self->leftTree_, self->rightTree_}) {
                    auto *item = findPath(
                        tree, tree == self->leftTree_ ? leftPath : rightPath);
                    const int revision =
                        tree == self->leftTree_ ? leftRevision : rightRevision;
                    if (item && item->data(0, kCompareRevisionRole).toInt() ==
                                    revision) {
                      item->setData(0, kStatusRole, static_cast<int>(status));
                      item->setData(0, kClassRole, static_cast<int>(pairClass));
                      item->setData(0, kFolderStatusMaskRole,
                                    statusBit(status));
                      item->setIcon(0, icons::markerIcon(status));
                      applyStatusMarker(item, status);
                      applyRowStyle(item, status, false);
                    }
                  }
                  ComparisonRun::refreshAncestorFolders(
                      findPath(self->leftTree_, leftPath),
                      findPath(self->rightTree_, rightPath));
                }
                const QString result =
                    equal ? "Files are identical." : "Files are different.";
                self->log(result + " " + QDir::toNativeSeparators(leftPath) +
                          " <-> " + QDir::toNativeSeparators(rightPath));
                if (showReport)
                  QMessageBox::information(self, ::openbc::i18n::t("folder.file_compare_report"), result);
              },
              Qt::QueuedConnection);
        }));
  }

  using TransferJob = QPair<QString, QString>; // source path, destination path

  void transferFile(const QString &sourcePath, const QString &destinationPath,
                    bool move, bool mirror = false) {
    transferFiles({TransferJob(sourcePath, destinationPath)}, move, mirror);
  }

  // Copies / moves every job in ONE background task and refreshes once at the end. Checks and
  // prompts are made once for the whole batch; a failing job does not stop the others.
  void transferFiles(const QList<TransferJob> &requested, bool move,
                     bool mirror = false) {
    struct Job {
      QString source, destination;
      RemoteProfile sourceProfile, destinationProfile;
      bool sourceRemote = false, destinationRemote = false;
    };
    QList<Job> jobs;
    QStringList skipped;
    for (const TransferJob &request : requested) {
      if (request.first.isEmpty() || request.second.isEmpty())
        continue;
      Job job;
      job.source = request.first;
      job.destination = request.second;
      if (job.source == job.destination) {
        skipped << ::openbc::i18n::t("folder.source_and_destination_are_the_same") +
                       QStringLiteral(": ") + job.source;
        continue;
      }
      job.sourceRemote = RemoteProfileStore::findProfileForPath(
          job.source, &job.sourceProfile);
      job.destinationRemote = RemoteProfileStore::findProfileForPath(
          job.destination, &job.destinationProfile);
      if (job.sourceRemote && job.destinationRemote &&
          job.sourceProfile.name == job.destinationProfile.name &&
          job.destination.startsWith(job.source + "/")) {
        skipped << ::openbc::i18n::t("folder.a_folder_cannot_be_moved_inside") +
                       QStringLiteral(": ") + job.source;
        continue;
      }
      if (!job.sourceRemote && !job.destinationRemote &&
          QFileInfo(job.source).isDir()) {
        const QString sourceAbsolute =
            QDir::cleanPath(QFileInfo(job.source).absoluteFilePath());
        const QString destinationAbsolute =
            QDir::cleanPath(QFileInfo(job.destination).absoluteFilePath());
        if (destinationAbsolute.startsWith(sourceAbsolute + QDir::separator())) {
          skipped << ::openbc::i18n::t("folder.a_folder_cannot_be_copied_inside") +
                         QStringLiteral(": ") + job.source;
          continue;
        }
      }
      jobs.append(job);
    }
    if (jobs.isEmpty()) {
      if (!skipped.isEmpty())
        QMessageBox::information(this, ::openbc::i18n::t("folder.transfer"),
                                 listPreview(skipped));
      return;
    }
    int existing = 0;
    for (const Job &job : jobs) {
      if (!job.destinationRemote && QFileInfo::exists(job.destination))
        ++existing;
    }
    if (existing > 0) {
      const QString question =
          jobs.size() == 1
              ? ::openbc::i18n::t("folder.replace_the_existing_destination_file")
              : ::openbc::i18n::t("folder.replace_n_existing", existing);
      if (QMessageBox::question(this, ::openbc::i18n::t("folder.replace_file"),
                                question) != QMessageBox::Yes)
        return;
    }
    if (!skipped.isEmpty()) {
      QMessageBox::information(this, ::openbc::i18n::t("folder.transfer"),
                               listPreview(skipped));
    }
    auto comparisonRun = run_;
    if (!comparisonRun)
      return;
    const QPointer<FolderCompareViewer> self(this);
    comparisonRun->pool.start(QRunnable::create([self, jobs, move, mirror]() {
      QStringList failures;
      QStringList done;
      for (const Job &job : jobs) {
        QString error;
        bool ok = sharedVfsBridge().copyEntry(
            job.source, job.sourceProfile, job.sourceRemote, job.destination,
            job.destinationProfile, job.destinationRemote, &error, mirror);
        if (ok && move)
          ok = sharedVfsBridge().deleteEntry(job.source, job.sourceProfile,
                                             job.sourceRemote, &error);
        if (ok)
          done << job.source + QStringLiteral(" -> ") + job.destination;
        else
          failures << job.source + QStringLiteral(": ") +
                          (error.isEmpty() ? QStringLiteral("?") : error);
      }
      QMetaObject::invokeMethod(
          qApp,
          [self, done, failures]() {
            if (!self)
              return;
            for (const QString &line : done)
              self->log(::openbc::i18n::t("folder.transferred_to", line.section(QStringLiteral(" -> "), 0, 0),
                                          line.section(QStringLiteral(" -> "), 1)));
            if (!failures.isEmpty()) {
              QMessageBox::warning(self, ::openbc::i18n::t("folder.transfer_failed"),
                                   listPreview(failures));
            }
            if (!done.isEmpty())
              self->refresh();
          },
          Qt::QueuedConnection);
    }));
  }

  // Copy / move / update / mirror of EVERY selected row from `sourceSide` to the other side.
  void transferNode(const NodeContext &ctx, Side sourceSide, bool move,
                    bool mirror) {
    const Side destinationSide =
        sourceSide == Side::Left ? Side::Right : Side::Left;
    QList<TransferJob> jobs;
    const auto sourceOf = [&](const NodeContext::SelectedNode &node) {
      return sourceSide == ctx.side ? node.path : node.otherPath;
    };
    for (const auto &node : withoutNested(ctx.selection, sourceOf)) {
      const QString sourcePath = sourceOf(node);
      if (sourcePath.isEmpty())
        continue; // nothing on the source side for this row
      const QString destinationParent = destinationSide == Side::Left
                                            ? node.leftParentPath
                                            : node.rightParentPath;
      jobs.append(TransferJob(
          sourcePath, ComparisonRun::childPath(
                          destinationParent, QFileInfo(sourcePath).fileName())));
    }
    if (jobs.isEmpty()) {
      QMessageBox::information(this, ::openbc::i18n::t("folder.synchronize"),
                               ::openbc::i18n::t("folder.the_selected_source_side_is_missing"));
      return;
    }
    transferFiles(jobs, move, mirror);
  }

  // Copy / move the selection into one chosen folder.
  void transferToFolder(const NodeContext &ctx, const QString &folder,
                        bool move) {
    QList<TransferJob> jobs;
    for (const auto &node :
         withoutNested(ctx.selection,
                       [](const NodeContext::SelectedNode &n) { return n.path; })) {
      if (!node.path.isEmpty())
        jobs.append(TransferJob(
            node.path, QDir(folder).filePath(QFileInfo(node.path).fileName())));
    }
    transferFiles(jobs, move);
  }

  // Deletes every selected row on the clicked side after ONE confirmation that names them all.
  void deleteNodes(const NodeContext &ctx) {
    QStringList paths;
    for (const auto &node :
         withoutNested(ctx.selection,
                       [](const NodeContext::SelectedNode &n) { return n.path; })) {
      if (!node.path.isEmpty())
        paths << node.path;
    }
    if (paths.isEmpty())
      return;
    QMessageBox box(
        QMessageBox::Question, ::openbc::i18n::t("common.delete"),
        paths.size() == 1
            ? ::openbc::i18n::t("folder.delete_this_entry_permanently")
            : ::openbc::i18n::t("folder.delete_n_entries_permanently", paths.size()),
        QMessageBox::Yes | QMessageBox::No, this);
    box.setInformativeText(listPreview(paths));
    box.setDefaultButton(QMessageBox::No);
    if (box.exec() != QMessageBox::Yes)
      return;
    const QPointer<FolderCompareViewer> self(this);
    QThreadPool::globalInstance()->start([self, paths]() {
      QStringList failures;
      for (const QString &path : paths) {
        RemoteProfile profile;
        const bool remote =
            RemoteProfileStore::findProfileForPath(path, &profile);
        QString error;
        if (!sharedVfsBridge().deleteEntry(path, profile, remote, &error))
          failures << path + QStringLiteral(": ") + error;
      }
      QMetaObject::invokeMethod(
          qApp,
          [self, failures]() {
            if (!self)
              return;
            if (!failures.isEmpty())
              QMessageBox::warning(self, ::openbc::i18n::t("folder.delete_failed"),
                                   listPreview(failures));
            self->refresh();
          },
          Qt::QueuedConnection);
    });
  }

  // Updates the modification time of every selected row on the clicked side.
  void touchNodes(const NodeContext &ctx) {
    QStringList paths;
    for (const auto &node : ctx.selection) {
      if (!node.path.isEmpty())
        paths << node.path;
    }
    if (paths.isEmpty())
      return;
    const QPointer<FolderCompareViewer> self(this);
    QThreadPool::globalInstance()->start([self, paths]() {
      QStringList failures;
      for (const QString &path : paths) {
        RemoteProfile profile;
        if (RemoteProfileStore::findProfileForPath(path, &profile)) {
          if (QFileInfo(path).isDir()) { // directory timestamps are not supported remotely
            failures << path + QStringLiteral(": ") +
                            ::openbc::i18n::t("folder.directory_timestamps_are_not_supported_by");
            continue;
          }
          QByteArray bytes;
          QString error;
          bool touched = sharedVfsBridge().remoteReadFile(
              profile, remoteRelativePath(path, profile), &bytes, &error);
          if (touched)
            touched = sharedVfsBridge().remoteWriteFile(
                profile, remoteRelativePath(path, profile), bytes, &error);
          if (!touched)
            failures << path + QStringLiteral(": ") + error;
        } else {
          QFile file(path);
          if (!(file.open(QIODevice::ReadWrite) &&
                file.setFileTime(QDateTime::currentDateTime(),
                                 QFileDevice::FileModificationTime)))
            failures << path + QStringLiteral(": ") +
                            ::openbc::i18n::t("folder.could_not_update_the_modification_time");
        }
      }
      QMetaObject::invokeMethod(
          qApp,
          [self, failures]() {
            if (!self)
              return;
            if (!failures.isEmpty())
              QMessageBox::warning(self, ::openbc::i18n::t("folder.touch_failed"),
                                   listPreview(failures));
            self->refresh();
          },
          Qt::QueuedConnection);
    });
  }

  void activateNodeAction(const NodeContext &ctx, const QString &action) {
    if (action == "Open Folder") {
      setPath(ctx.side == Side::Left ? leftPath_ : rightPath_, ctx.path);
      refresh();
    } else if (action == "Open") {
      auto *tree = treeFor(ctx.side);
      if (auto *item = findPath(tree, ctx.path))
        openTextCompare(tree, item);
    } else if (action == "Open Subfolders" || action == "Close Subfolders") {
      auto *tree = treeFor(ctx.side);
      if (auto *item = findPath(tree, ctx.path)) {
        if (action == "Open Subfolders")
          tree->expandItem(item);
        else
          tree->collapseItem(item);
      }
    } else if (action == "Set as Base Folder") {
      setPath(ctx.side == Side::Left ? leftPath_ : rightPath_, ctx.path);
      refresh();
    } else if (action == "Set as Base on Other Side") {
      setPath(ctx.side == Side::Left ? rightPath_ : leftPath_, ctx.path);
      refresh();
    } else if (action == "Open in New View") {
      if (onNewFolderCompare) {
        const QString other =
            ctx.otherPath.isEmpty()
                ? pathText(ctx.side == Side::Left ? rightPath_ : leftPath_)
                : ctx.otherPath;
        onNewFolderCompare(ctx.side == Side::Left ? ctx.path : other,
                           ctx.side == Side::Right ? ctx.path : other);
      }
    } else if (action == "Compare To...") {
      const QString chosen =
          QFileDialog::getOpenFileName(this, ::openbc::i18n::t("folder.choose_file_to_compare"));
      if (!chosen.isEmpty())
        compareNodeFiles(ctx, false, chosen);
    } else if (action == "Align With...") {
      const QString chosen =
          QFileDialog::getOpenFileName(this, ::openbc::i18n::t("folder.choose_file_to_align_with"));
      if (!chosen.isEmpty()) {
        const QString leftPath = ctx.side == Side::Left ? ctx.path : chosen;
        const QString rightPath = ctx.side == Side::Right ? ctx.path : chosen;
        openTextComparePaths(leftPath, rightPath);
      }
    } else if (action == "Compare as Binary") {
      const QString leftPath =
          ctx.side == Side::Left ? ctx.path : ctx.otherPath;
      const QString rightPath =
          ctx.side == Side::Right ? ctx.path : ctx.otherPath;
      openViewerComparePaths(leftPath, rightPath, "binary",
                             &FolderCompareViewer::onBinaryCompare);
    } else if (action == "Compare as Hex") {
      const QString leftPath =
          ctx.side == Side::Left ? ctx.path : ctx.otherPath;
      const QString rightPath =
          ctx.side == Side::Right ? ctx.path : ctx.otherPath;
      openHexComparePaths(leftPath, rightPath);
    } else if (action == "Compare Contents...") {
      if (ctx.isDir)
        compareFolderNode(ctx);
      else
        compareNodeFiles(ctx, false);
    } else if (action == "File Compare Report...") {
      compareNodeFiles(ctx, true);
    } else if (action == "Copy Filename") {
      QStringList names;
      for (const auto &node : ctx.selection) {
        const QString path = node.path.isEmpty() ? node.otherPath : node.path;
        if (!path.isEmpty())
          names << QFileInfo(path).fileName();
      }
      if (names.isEmpty())
        names << QFileInfo(ctx.displayPath()).fileName();
      QApplication::clipboard()->setText(names.join(QLatin1Char('\n')));
    } else if (action == "Refresh Selection") {
      refresh();
    } else if (action == "Ignored" || action == "Exclude" ||
               action == "Exclude...") {
      for (const auto &node : ctx.selection) {
        if (node.path.isEmpty())
          continue;
        if (ignoredPaths_.contains(node.path))
          ignoredPaths_.remove(node.path);
        else
          ignoredPaths_.insert(node.path);
      }
      refresh();
    } else if (action == "Rename") {
      renameSelected(treeFor(ctx.side));
    } else if (action == "New Folder" || action == "New File") {
      createEntry(ctx, action == "New Folder");
    } else if (action == "Copy to Right..." || action == "Copy to Left..." ||
               action == "Move to Right..." || action == "Move to Left...") {
      const bool move = action.startsWith("Move");
      transferNode(ctx, ctx.side, move, false);
    } else if (action == "Copy to Folder..." || action == "Move to Folder...") {
      const QString folder =
          QFileDialog::getExistingDirectory(this, ::openbc::i18n::t("folder.choose_destination_folder"));
      if (!folder.isEmpty())
        transferToFolder(ctx, folder, action.startsWith("Move"));
    } else if (action == "Delete...") {
      deleteNodes(ctx);
    } else if (action == "Attributes...") {
      QStringList paths;
      for (const auto &node : ctx.selection) {
        if (!node.path.isEmpty())
          paths << node.path;
      }
      if (paths.isEmpty())
        return;
      if (RemoteProfileStore::findProfileForPath(paths.first(), nullptr)) {
        QMessageBox::information(
            this, ::openbc::i18n::t("common.attributes"),
            ::openbc::i18n::t("folder.attributes_are_unavailable_for_this_provider"));
      } else {
        const QPointer<FolderCompareViewer> self(this);
        QThreadPool::globalInstance()->start([self, paths]() {
          QStringList blocks;
          for (const QString &path : paths.mid(0, 10)) {
            const QFileInfo info(path);
            const QString block =
                QString("Size: %1 bytes\nModified: %2\nPermissions: %3")
                    .arg(info.size())
                    .arg(info.lastModified().toString())
                    .arg(static_cast<int>(info.permissions()), 0, 16);
            blocks << (paths.size() > 1 ? info.fileName() + QStringLiteral("\n") + block : block);
          }
          if (paths.size() > 10)
            blocks << ::openbc::i18n::t("folder.and_n_more", paths.size() - 10);
          const QString details = blocks.join(QStringLiteral("\n\n"));
          QMetaObject::invokeMethod(
              qApp,
              [self, details]() {
                if (self)
                  QMessageBox::information(self, ::openbc::i18n::t("common.attributes"), details);
              },
              Qt::QueuedConnection);
        });
      }
    } else if (action == "Touch...") {
      touchNodes(ctx);
    } else if (action == "Update Right..." || action == "Update Left...") {
      const Side destination =
          action == "Update Right..." ? Side::Right : Side::Left;
      transferNode(ctx, destination == Side::Right ? Side::Left : Side::Right,
                   false, false);
    } else if (action == "Update Both...") {
      QMessageBox choice(this);
      choice.setWindowTitle(::openbc::i18n::t("folder.update_both_sides"));
      choice.setText(::openbc::i18n::t("folder.choose_which_side_is_the_source"));
      auto *useLeft = choice.addButton("Use Left", QMessageBox::AcceptRole);
      auto *useRight = choice.addButton("Use Right", QMessageBox::AcceptRole);
      choice.addButton(QMessageBox::Cancel);
      choice.exec();
      if (choice.clickedButton() == useLeft)
        transferNode(ctx, Side::Left, false, false);
      else if (choice.clickedButton() == useRight)
        transferNode(ctx, Side::Right, false, false);
    } else if (action == "Mirror to Right..." ||
               action == "Mirror to Left...") {
      const Side source =
          action == "Mirror to Right..." ? Side::Left : Side::Right;
      if (QMessageBox::question(
              this, ::openbc::i18n::t("folder.mirror"),
              ::openbc::i18n::t("folder.remove_destination_only_entries_and_mirror")) ==
          QMessageBox::Yes) {
        transferNode(ctx, source, false, true);
      }
    } else if (action == "Open Containing Folder") {
      const QString directory =
          ctx.isDir ? ctx.path : QFileInfo(ctx.path).absolutePath();
      if (RemoteProfileStore::findProfileForPath(directory, nullptr)) {
        QMessageBox::information(
            this, ::openbc::i18n::t("folder.explorer"),
            ::openbc::i18n::t("folder.remote_paths_are_not_available_in"));
      } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
      }
    }
  }

  void buildNodeMenu(QMenu &menu, const NodeContext &ctx) {
    namespace mi = icons::menuicons;
    const bool toRight = ctx.side == Side::Left; // "the other side"
    const QString other = toRight ? "Right" : "Left";

    // ---- open / navigate
    QAction *open =
        addNodeAction(&menu, ctx, ctx.isDir ? "Open Folder" : "Open");
    QFont defaultFont = open->font();
    defaultFont.setBold(true); // the default (double-click) action
    open->setFont(defaultFont);
    if (ctx.isDir) {
      addNodeAction(&menu, ctx, "Open Subfolders");
      addNodeAction(&menu, ctx, "Close Subfolders");
      addNodeAction(&menu, ctx, "Set as Base Folder");
      addNodeAction(&menu, ctx, "Set as Base on Other Side");
      addNodeAction(&menu, ctx, "Open in New View");
    }
    QMenu *openWith = menu.addMenu(::openbc::i18n::t("common.open_with"));
    openWith->menuAction()->setEnabled(ctx.existsHere);
    fillProviderMenu(openWith, ctx, populateOpenWithMenu);
    if (!ctx.isDir) {
      addNodeAction(&menu, ctx, "Compare To...", {}, "F7");
      addNodeAction(&menu, ctx, "Align With...", {}, "F6");
      if (onBinaryCompare)
        addNodeAction(&menu, ctx, "Compare as Binary");
      if (onHexCompare)
        addNodeAction(&menu, ctx, "Compare as Hex");
    }
    menu.addSeparator();

    // ---- operate on the node
    addNodeAction(&menu, ctx, "Compare Contents...", mi::compareContents());
    addNodeAction(&menu, ctx, "Copy to " + other + "...",
                  mi::copyArrow(toRight), toRight ? "Ctrl+R" : "Ctrl+L");
    addNodeAction(&menu, ctx, "Move to " + other + "...",
                  mi::moveArrow(toRight));
    addNodeAction(&menu, ctx, "Copy to Folder...", mi::copyToFolder());
    addNodeAction(&menu, ctx, "Move to Folder...", mi::moveToFolder());
    addNodeAction(&menu, ctx, "Delete...", mi::remove());
    addNodeAction(&menu, ctx, "Rename", mi::rename(), "F2");
    addNodeAction(&menu, ctx, "Attributes...");
    addNodeAction(&menu, ctx, "Touch...", mi::touch());
    addNodeAction(&menu, ctx, ctx.isDir ? "Exclude" : "Exclude...");
    addNodeAction(&menu, ctx, "Copy Filename");

    QMenu *create = menu.addMenu(::openbc::i18n::t("folder.create"));
    addNodeAction(create, ctx, "New Folder", mi::newFolder(), {}, false);
    addNodeAction(create, ctx, "New File", {}, {}, false);
    create->menuAction()->setEnabled(!ctx.parentPath.isEmpty());

    // Ignored entries are omitted from subsequent session comparisons.
    const bool ignored = ignoredPaths_.contains(ctx.path);
    addNodeAction(&menu, ctx, "Ignored", ignored ? mi::check() : QIcon());

    addNodeAction(&menu, ctx, "Refresh Selection", {}, "Shift+F5",
                  /*needsNode=*/false);
    if (!ctx.isDir) {
      addNodeAction(&menu, ctx, "File Compare Report...", mi::report());
    }
    menu.addSeparator();

    // ---- synchronize (acts on the whole comparison, not on this node)
    QMenu *sync = menu.addMenu(::openbc::i18n::t("folder.synchronize"));
    addNodeAction(sync, ctx, "Update Right...", mi::update(mi::SyncDir::Right),
                  {}, false);
    addNodeAction(sync, ctx, "Update Left...", mi::update(mi::SyncDir::Left),
                  {}, false);
    addNodeAction(sync, ctx, "Update Both...", mi::update(mi::SyncDir::Both),
                  {}, false);
    addNodeAction(sync, ctx, "Mirror to Right...",
                  mi::mirror(mi::SyncDir::Right), "Shift+Ctrl+R", false);
    addNodeAction(sync, ctx, "Mirror to Left...", mi::mirror(mi::SyncDir::Left),
                  "Shift+Ctrl+L", false);
    menu.addSeparator();

    QMenu *explorer = menu.addMenu(::openbc::i18n::t("folder.explorer"));
    explorer->menuAction()->setEnabled(ctx.existsHere);
    fillProviderMenu(explorer, ctx, populateExplorerMenu);
  }

  // Adds one entry that logs when activated. Entries that work on the node
  // itself (`needsNode`) are greyed out on the empty side of an orphan row.
  // Inside a submenu the log line is prefixed with the submenu's title.
  QAction *addNodeAction(QMenu *menu, const NodeContext &ctx,
                         const QString &text, const QIcon &icon = QIcon(),
                         const QString &shortcut = QString(),
                         bool needsNode = true) {
    QAction *action = menu->addAction(icon, text);
    if (!shortcut.isEmpty()) {
      // Shown right-aligned; the action is not attached to a widget, so it
      // does not become a global shortcut.
      action->setShortcut(QKeySequence(shortcut));
      action->setShortcutVisibleInContextMenu(true);
    }
    action->setEnabled(ctx.existsHere || !needsNode);
    connect(action, &QAction::triggered, this,
            [this, ctx, text]() { activateNodeAction(ctx, text); });
    return action;
  }

  // Lets a provider fill a submenu, or falls back to a single dummy entry.
  void fillProviderMenu(
      QMenu *submenu, const NodeContext &ctx,
      const std::function<void(QMenu *, const NodeContext &)> &provider) {
    if (provider) {
      provider(submenu, ctx);
      return;
    }
    if (submenu->title() == "Open With") {
      QAction *defaultApplication = submenu->addAction(::openbc::i18n::t("common.default_application"));
      QAction *chooseProgram = submenu->addAction(::openbc::i18n::t("common.choose_program"));
      connect(defaultApplication, &QAction::triggered, this, [this, ctx]() {
        if (RemoteProfileStore::findProfileForPath(ctx.path, nullptr)) {
          QMessageBox::information(
              this, ::openbc::i18n::t("common.open_with"),
              ::openbc::i18n::t("folder.no_local_application_can_open_a"));
        } else {
          QDesktopServices::openUrl(QUrl::fromLocalFile(ctx.path));
        }
      });
      connect(chooseProgram, &QAction::triggered, this, [this, ctx]() {
        if (RemoteProfileStore::findProfileForPath(ctx.path, nullptr)) {
          QMessageBox::information(this, ::openbc::i18n::t("common.open_with"),
                                   ::openbc::i18n::t("folder.download_the_remote_file_before_opening"));
          return;
        }
        const QString program =
            QFileDialog::getOpenFileName(this, ::openbc::i18n::t("common.choose_application"));
        if (!program.isEmpty())
          QProcess::startDetached(program, {ctx.path});
      });
    } else {
      addNodeAction(submenu, ctx, "Open Containing Folder", QIcon(), {}, true);
    }
  }

  void syncHorizontal(QScrollBar *source, QScrollBar *target) {
    if (syncingScroll_ || !source || !target) {
      return;
    }
    syncingScroll_ = true;
    const int sourceRange = source->maximum() - source->minimum();
    const int targetRange = target->maximum() - target->minimum();
    const int sourceOffset = source->value() - source->minimum();
    const int targetValue =
        sourceRange > 0
            ? target->minimum() +
                  (sourceOffset * targetRange + sourceRange / 2) / sourceRange
            : target->minimum();
    target->setValue(targetValue);
    syncingScroll_ = false;
  }

  void syncVertical(QTreeWidget *source, QTreeWidget *target) {
    if (syncingScroll_ || !source || !target) {
      return;
    }
    auto *sourceItem = source->itemAt(1, 1);
    auto *targetItem = pairedItem(sourceItem, target);
    if (!targetItem) {
      return;
    }
    syncingScroll_ = true;
    const int sourceTop = source->visualItemRect(sourceItem).top();
    target->scrollToItem(targetItem, QAbstractItemView::PositionAtTop);
    const int targetTop = target->visualItemRect(targetItem).top();
    target->verticalScrollBar()->setValue(target->verticalScrollBar()->value() +
                                          targetTop - sourceTop);
    syncingScroll_ = false;
  }

  void connectScrollSync() {
    auto *lv = leftTree_->verticalScrollBar();
    auto *rv = rightTree_->verticalScrollBar();
    auto *lh = leftTree_->horizontalScrollBar();
    auto *rh = rightTree_->horizontalScrollBar();
    connect(lv, &QScrollBar::valueChanged, this,
            [this](int) { syncVertical(leftTree_, rightTree_); });
    connect(rv, &QScrollBar::valueChanged, this,
            [this](int) { syncVertical(rightTree_, leftTree_); });
    connect(lv, &QScrollBar::rangeChanged, this,
            [this](int, int) { syncVertical(leftTree_, rightTree_); });
    connect(rv, &QScrollBar::rangeChanged, this,
            [this](int, int) { syncVertical(rightTree_, leftTree_); });
    connect(lh, &QScrollBar::valueChanged, this,
            [this, lh, rh](int) { syncHorizontal(lh, rh); });
    connect(rh, &QScrollBar::valueChanged, this,
            [this, lh, rh](int) { syncHorizontal(rh, lh); });
    connect(lh, &QScrollBar::rangeChanged, this,
            [this, lh, rh](int, int) { syncHorizontal(lh, rh); });
    connect(rh, &QScrollBar::rangeChanged, this,
            [this, lh, rh](int, int) { syncHorizontal(rh, lh); });
    // The user took over the scroll bar: stop restoring the remembered position.
    for (QScrollBar *bar : {lv, rv}) {
      connect(bar, &QAbstractSlider::actionTriggered, this,
              [this](int) { pendingView_.valid = false; });
    }
  }

  // ------------------------------------------------ view state across refresh
  // A refresh (after a copy/move/delete, F5, an option toggle) rebuilds both trees, which
  // used to leave the view at the top. For an unchanged folder pair the first visible row
  // (plus its offset), the scroll values and each tree's current row are remembered here and
  // put back as soon as that row exists again (progress ticks) and once more at completion.
  struct ViewState {
    bool valid = false;
    QString topPath;      // first visible row of the left tree
    int topOffset = 0;    // its top edge relative to the viewport
    int vertical = 0;     // fallback when the row no longer exists
    int horizontal = 0;
    QString leftCurrent;  // current row of each tree
    QString rightCurrent;
    QStringList leftSelected;  // every selected row of each tree (multi-selection survives a refresh)
    QStringList rightSelected;
  };

  static QStringList selectedPaths(const QTreeWidget *tree) {
    QStringList paths;
    for (QTreeWidgetItem *item : tree->selectedItems()) {
      const QString path = item->data(0, kPathRole).toString();
      if (!path.isEmpty())
        paths << path;
    }
    return paths;
  }

  // Re-selects `paths` in one pass over the tree. Rows that no longer exist (moved, deleted) are
  // simply not selected; the other side's counterparts follow through the selection mirroring.
  static void selectPaths(QTreeWidget *tree, const QStringList &paths) {
    if (paths.isEmpty())
      return;
    const QSet<QString> wanted(paths.cbegin(), paths.cend());
    std::function<void(QTreeWidgetItem *)> visit = [&](QTreeWidgetItem *item) {
      if (wanted.contains(item->data(0, kPathRole).toString()))
        item->setSelected(true);
      for (int i = 0; i < item->childCount(); ++i)
        visit(item->child(i));
    };
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
      visit(tree->topLevelItem(i));
  }

  void captureViewStateForRefresh() {
    const QString left = leftText();
    const QString right = rightText();
    const bool samePair = left == lastRefreshLeft_ && right == lastRefreshRight_;
    lastRefreshLeft_ = left;
    lastRefreshRight_ = right;
    if (!samePair) {
      pendingView_.valid = false;
      return;
    }
    // Refreshing again while a restore is still pending: the trees are only partly built, so
    // keep the state captured from the fully built view.
    if (pendingView_.valid || leftTree_->topLevelItemCount() == 0)
      return;
    ViewState state;
    state.valid = true;
    if (auto *top = leftTree_->itemAt(1, 1)) {
      state.topPath = top->data(0, kPathRole).toString();
      state.topOffset = leftTree_->visualItemRect(top).top();
    }
    state.vertical = leftTree_->verticalScrollBar()->value();
    state.horizontal = leftTree_->horizontalScrollBar()->value();
    if (auto *item = leftTree_->currentItem())
      state.leftCurrent = item->data(0, kPathRole).toString();
    if (auto *item = rightTree_->currentItem())
      state.rightCurrent = item->data(0, kPathRole).toString();
    state.leftSelected = selectedPaths(leftTree_);
    state.rightSelected = selectedPaths(rightTree_);
    pendingView_ = std::move(state);
  }

  // `final` = the comparison is complete: apply whatever is left, with fallbacks.
  void restoreViewState(bool final) {
    if (!pendingView_.valid)
      return;
    auto *anchor = findPath(leftTree_, pendingView_.topPath);
    if (!anchor && !final)
      return;  // its folder has not been listed yet
    auto *vbar = leftTree_->verticalScrollBar();
    if (final) {
      for (auto [tree, path] : {std::pair<QTreeWidget *, QString>{leftTree_, pendingView_.leftCurrent},
                                std::pair<QTreeWidget *, QString>{rightTree_, pendingView_.rightCurrent}}) {
        if (auto *item = findPath(tree, path)) {
          const QSignalBlocker blocker(tree);  // no selection-sync side effects while restoring
          tree->setCurrentItem(item, 0, QItemSelectionModel::NoUpdate);
        }
      }
      // Put the multi-selection back: a copy / move / delete / refresh must not reduce it to
      // one row (or none). Only rows that still exist are selected.
      selectPaths(leftTree_, pendingView_.leftSelected);
      selectPaths(rightTree_, pendingView_.rightSelected);
    }
    if (anchor) {
      leftTree_->scrollToItem(anchor, QAbstractItemView::PositionAtTop);
      vbar->setValue(vbar->value() + leftTree_->visualItemRect(anchor).top() - pendingView_.topOffset);
    } else {
      vbar->setValue(qMin(pendingView_.vertical, vbar->maximum()));
    }
    if (final)
      leftTree_->horizontalScrollBar()->setValue(qMin(pendingView_.horizontal, leftTree_->horizontalScrollBar()->maximum()));
  }

  // ---------------------------------------------------------------- helpers
  static QString pathText(const QComboBox *combo) {
    return combo->currentText().trimmed();
  }

  static QString folderLabel(const QString &path) {
    if (path.isEmpty()) {
      return {};
    }
    const QString name = QFileInfo(QDir::cleanPath(path)).fileName();
    return name.isEmpty() ? QDir::toNativeSeparators(path) : name;
  }

  static void remember(QComboBox *combo, const QString &text) {
    if (text.isEmpty()) {
      return;
    }
    const QSignalBlocker blocker(combo);
    const int existing = combo->findText(text);
    if (existing >= 0) {
      combo->removeItem(existing);
    }
    combo->insertItem(0, text);
    combo->setCurrentIndex(0);
  }

  static void setPath(QComboBox *combo, const QString &text) {
    combo->setEditText(text);
  }

  // Used by the "Select Left/Right folder..." menu actions, which need
  // the same picking dialog as the path row's own Browse button but are
  // triggered from the menu bar rather than a click on that button.
  void chooseFolder(PathSelector *selector, const QString &side) {
    const QString selected = selector->pickPath();
    if (!selected.isEmpty()) {
      selector->setText(selected);
      refresh();
      log(::openbc::i18n::t("folder.resource_selected", side, selected));
    }
  }

  // Move BOTH sides to their parent folder with a single refresh.
  void goUpBoth() {
    bool moved = false;
    for (QComboBox *combo : {leftPath_, rightPath_}) {
      QDir dir(pathText(combo));
      if (!pathText(combo).isEmpty() && dir.cdUp()) {
        setPath(combo, dir.absolutePath());
        moved = true;
      }
    }
    if (moved) {
      refresh();
      log(::openbc::i18n::t("folder.both_folders_moved_up_to_their"));
    }
  }

  void updateTitle() {
    setToolTip(detailedTitle());
    if (onTitleChanged) {
      onTitleChanged();
    }
  }

  void updateFooter() {
    const int lf = run_ ? run_->leftFiles : 0;
    const int rf = run_ ? run_->rightFiles : 0;
    const qint64 lb = run_ ? run_->leftBytes : 0;
    const qint64 rb = run_ ? run_->rightBytes : 0;
    leftCount_->setText(::openbc::i18n::t("folder.file_s", lf, formatBytes(lb)));
    rightCount_->setText(
        ::openbc::i18n::t("folder.file_s", rf, formatBytes(rb)));
    if (!run_) {
      leftFree_->clear();
      rightFree_->clear();
    }
  }

  // Hide rows whose kind is switched off in the toolbar. A folder stays
  // visible while any row below it is visible.
  bool filterRows(QTreeWidgetItem *left, QTreeWidgetItem *right) {
    bool visible = false;
    if (left->childCount() > 0) {
      for (int i = 0; i < left->childCount() && i < right->childCount(); ++i) {
        visible = filterRows(left->child(i), right->child(i)) || visible;
      }
    } else {
      const int cls = left->data(0, kClassRole).toInt();
      visible =
          cls < 0 || cls >= kPairClassCount || showActions_[cls]->isChecked();
      if (visible && minorAction_ && minorAction_->isChecked() &&
          isTimestampOnlyDifference(left, right, cls))
        visible = false;
    }
    left->setHidden(!visible);
    right->setHidden(!visible);
    return visible;
  }

  void applyViewFilter() {
    const int count = std::min(leftTree_->topLevelItemCount(),
                               rightTree_->topLevelItemCount());
    for (int i = 0; i < count; ++i) {
      filterRows(leftTree_->topLevelItem(i), rightTree_->topLevelItem(i));
    }
    if (gutterStatus_)
      gutterStatus_->update();
  }

  // ---------------------------------------------------------------- members
  QToolBar *toolbar_ = nullptr;
  PathSelector *leftSelector_ = nullptr;
  PathSelector *rightSelector_ = nullptr;
  QComboBox *leftPath_ = nullptr;
  QComboBox *rightPath_ = nullptr;
  QToolButton *leftBrowse_ = nullptr;
  QToolButton *rightBrowse_ = nullptr;
  QToolButton *leftUp_ = nullptr;
  QToolButton *rightUp_ = nullptr;
  QToolButton *bothUp_ = nullptr;
  CompareTree *leftTree_ = nullptr;
  CompareTree *rightTree_ = nullptr;
  CompareStatusGutter *gutterStatus_ = nullptr;
  QLabel *leftCount_ = nullptr;
  QLabel *rightCount_ = nullptr;
  QLabel *leftFree_ = nullptr;
  QLabel *rightFree_ = nullptr;
  QComboBox *modeCombo_ = nullptr;
  QComboBox *filterCombo_ = nullptr;
  QPushButton *nameFiltersButton_ = nullptr;
  QPlainTextEdit *console_ = nullptr;
  QSplitter *splitter_ = nullptr;
  QSettings *preferences_ = nullptr;
  OptionsStore *optionsStore_ = nullptr;
  QString includeFilesText_ = QStringLiteral("*.*");
  QString excludeFilesText_;
  QString includeFoldersText_ = QStringLiteral("*");
  QString excludeFoldersText_ = QStringLiteral(".git\nnode_modules");
  std::unique_ptr<FileChangeController> changes_;  // external-change notice + reload (common/file_change_controller.h)
  QSet<QString> expandedPaths_;
  ViewState pendingView_;        // scroll position / selection to restore after the running refresh
  QString lastRefreshLeft_;      // folder pair of the previous refresh (view state is kept only for the same pair)
  QString lastRefreshRight_;
  QString instrumentationSessionId_ =
      QUuid::createUuid().toString(QUuid::WithoutBraces);

  QAction *compareAction_ = nullptr;
  QAction *refreshAction_ = nullptr;
  QAction *swapAction_ = nullptr;
  QAction *selectLeftAction_ = nullptr;
  QAction *selectRightAction_ = nullptr;
  QAction *showActions_[kPairClassCount] = {};
  QAction *expandAllAction_ = nullptr;
  QAction *collapseAllAction_ = nullptr;
  QAction *contentsAction_ = nullptr;
  QAction *timestampsAction_ = nullptr;
  QAction *archivesAction_ = nullptr;
  QAction *filterApplyAction_ = nullptr;
  QAction *filterClearAction_ = nullptr;
  QAction *consoleAction_ = nullptr;
  QAction *editSelectionAction_ = nullptr;
  QAction *findAction_ = nullptr;
  QAction *optionsAction_ = nullptr;
  QAction *allAction_ = nullptr;
  QAction *diffsAction_ = nullptr;
  QAction *sameAction_ = nullptr;
  QAction *minorAction_ = nullptr;
  QAction *rulesAction_ = nullptr;
  QAction *copyAction_ = nullptr;
  QAction *copyToRightAction_ = nullptr;
  QAction *copyToLeftAction_ = nullptr;
  QAction *moveToRightAction_ = nullptr;
  QAction *moveToLeftAction_ = nullptr;
  QAction *copyToFolderAction_ = nullptr;
  std::pair<QColor (*)(), QColor (*)()> diffPresetColors_[kDiffPresetCount] = {};
  bool diffPresetGlyph_[kDiffPresetCount] = {};
  QAction *moveToFolderAction_ = nullptr;
  QAction *diffPresetActions_[kDiffPresetCount] = {};
  int diffPresetMasks_[kDiffPresetCount] = {};
  QToolButton *diffsButton_ = nullptr;
  QToolButton *copyButton_ = nullptr;

  std::shared_ptr<ComparisonRun> run_;
  bool syncingScroll_ = false;
  QSet<QString> ignoredPaths_; // paths marked "Ignored" in the context menu
  QPointer<CompareTree> pendingEditTree_;
  QString pendingEditPath_;
};

} // namespace openbc::app