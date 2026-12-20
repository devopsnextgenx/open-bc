#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <cstdio>

#include "home/session_history.h"

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir configHome;
    if (!configHome.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());

    const QString root = QDir::cleanPath(configHome.path() + "/open-bc");
    CHECK(openbc::app::SessionHistory::rootPath() == root);
    openbc::app::SessionHistory::record("text", "/left.txt", "/right.txt");
    CHECK(QFileInfo::exists(root + "/sessions/history.json"));

    std::printf(failures ? "%d FAILURE(S)\n" : "session_history_test: all passed\n", failures);
    return failures ? 1 : 0;
}
