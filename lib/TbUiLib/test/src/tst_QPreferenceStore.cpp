/*
 Copyright (C) 2025 Kristian Duske

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include <QCoreApplication>
#include <QJsonObject>
#include <QLockFile>
#include <QtSystemDetection>

#include "Observer.h"
#include "TestEnvironment.h"
#include "base/KeySequence.h"
#include "fs/TestEnvironment.h"
#include "ui/CatchConfig.h"
#include "ui/QPathUtils.h"
#include "ui/QPreferenceStore.h"

#include <chrono> // IWYU pragma: keep
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace tb::ui
{

using namespace std::chrono_literals;
using namespace std::string_literals;

TEST_CASE("QPreferenceStore")
{
  auto checkAndWaitUntil = [mutex = std::mutex{},
                            conditionVariable = std::condition_variable{}](
                             const auto endTime, const auto& condition) mutable {
    while (std::chrono::steady_clock::now() < endTime)
    {
      qApp->processEvents();

      auto lock = std::unique_lock{mutex};
      if (conditionVariable.wait_for(lock, 10ms, condition))
      {
        return true;
      }
    }

    return false;
  };

  auto env = fs::TestEnvironment{};

  const auto preferenceFilename = "prefs.json";
  const auto preferenceFilePath = env.dir() / preferenceFilename;

  SECTION("loading and saving preferences")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "asdf"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};

    SECTION("loading a transient preference returns false")
    {
      auto value = std::string{};
      CHECK(!preferenceStore.load("some/other/path", value));
      CHECK(value == "");
    }

    SECTION("loading a persistent preference returns the persistent value")
    {
      auto value = std::string{};
      CHECK(preferenceStore.load("some/path", value));
      CHECK(value == "asdf");
    }

    SECTION("saving a preference updates its value")
    {
      const auto path = GENERATE("some/path", "some/other/path");

      preferenceStore.save(path, "fdsa"s);

      auto value = std::string{};
      CHECK(preferenceStore.load(path, value));
      CHECK(value == "fdsa");

      SECTION("saving the preference again updates its value")
      {
        preferenceStore.save(path, "qwer"s);
        CHECK(preferenceStore.load(path, value));
        CHECK(value == "qwer");
      }
    }
  }

  SECTION("missing preference file")
  {
    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};

    auto value = std::string{};
    CHECK(!preferenceStore.load("some/path", value));
    CHECK(value == "");
  }

  SECTION("loads preference file")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "asdf"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};

    auto value = std::string{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == "asdf");
  }

  SECTION("loads legacy shortcut string as key sequence vector")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "Ctrl+Alt+W"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};

    auto value = std::vector<KeySequence>{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == std::vector<KeySequence>{KeySequence{"Ctrl+Alt+W"}});
  }

  SECTION("filters unsupported shortcuts")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": ["A", "Caps Lock", "Ctrl+Caps Lock", "Num Lock", "Scroll Lock", "Ctrl+Return"]
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};

    auto value = std::vector<KeySequence>{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(
      value == std::vector<KeySequence>{KeySequence{"A"}, KeySequence{"Ctrl+Return"}});
  }

  SECTION("preferences aren't saved immediately")
  {
    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 500ms};

    preferenceStore.save("some/path", "asdf"s);
    CHECK(!env.fileExists(preferenceFilename));
  }

  // even with Qt::PreciseTimer, a loaded machine may cause the timer to fire slightly
  // early, so lower bounds on the save delay must be checked with some tolerance
  const auto notBefore = [](const auto saveTime, const auto saveDelay) {
    return std::chrono::steady_clock::now() >= saveTime + (saveDelay * 9) / 10;
  };

  SECTION("preferences are saved after a delay")
  {
    constexpr auto saveDelay = 100ms;
    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), saveDelay};

    preferenceStore.save("some/path", "asdf"s);
    const auto saveTime = std::chrono::steady_clock::now();

    REQUIRE(!env.fileExists(preferenceFilename));

    // the timeout is generous because a loaded machine can delay the timer arbitrarily
    REQUIRE(checkAndWaitUntil(
      saveTime + 10s, [&]() { return env.fileExists(preferenceFilename); }));
    CHECK(notBefore(saveTime, saveDelay));

    CHECK(env.loadFile(preferenceFilename) == R"({
    "some/path": "asdf"
}
)");
  }

  SECTION("preferences save delay extends when new values are set")
  {
    constexpr auto saveDelay = 1000ms;
    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), saveDelay};

    preferenceStore.save("some/path", "asdf"s);
    const auto firstSaveTime = std::chrono::steady_clock::now();

    REQUIRE(!checkAndWaitUntil(firstSaveTime + saveDelay / 4, [&]() {
      return env.fileExists(preferenceFilename);
    }));

    preferenceStore.save("some/path", "fdsa"s);
    const auto secondSaveTime = std::chrono::steady_clock::now();

    // the test is only meaningful if the second save extended a pending save delay
    REQUIRE(secondSaveTime < firstSaveTime + saveDelay);

    // the file is written eventually, but not before the extended delay has elapsed
    REQUIRE(checkAndWaitUntil(
      secondSaveTime + 10s, [&]() { return env.fileExists(preferenceFilename); }));
    CHECK(notBefore(secondSaveTime, saveDelay));

    CHECK(env.loadFile(preferenceFilename) == R"({
    "some/path": "fdsa"
}
)");
  }

  SECTION("preferences reload when the file changes on disk")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "asdf"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 500ms};
    auto preferencesWereReloaded = Observer<std::vector<std::filesystem::path>>{
      preferenceStore.preferencesWereReloadedNotifier};

    auto value = std::string{};
    REQUIRE(preferenceStore.load("some/path", value));
    REQUIRE(value == "asdf");

    // the file must be replaced atomically and with a distinct modification time,
    // otherwise the file system watcher may not report the change (see
    // TestEnvironment::createFileAtomically)
    env.createFileAtomically(preferenceFilename, R"({
  "some/path": "fdsa"
}
)");

    CHECK(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return !preferencesWereReloaded.notifications.empty();
    }));

    CHECK(
      preferencesWereReloaded.notifications
      == std::vector<std::vector<std::filesystem::path>>{{"some/path"}});

    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == "fdsa");
  }

  SECTION("self-save does not emit spurious reload and keeps watching subsequent external edits")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "initial"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};
    auto preferencesWereReloaded = Observer<std::vector<std::filesystem::path>>{
      preferenceStore.preferencesWereReloadedNotifier};

    preferenceStore.save("some/path", "saved_locally"s);

    REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return env.fileExists(preferenceFilename)
             && env.loadFile(preferenceFilename).find("saved_locally")
                  != std::string::npos;
    }));

    // Give the file system watcher time to deliver any queued notifications from our own
    // atomic commit; no spurious reload notification should be emitted.
    CHECK_FALSE(checkAndWaitUntil(std::chrono::steady_clock::now() + 250ms, [&]() {
      return !preferencesWereReloaded.notifications.empty();
    }));

    // A subsequent external atomic edit must still be detected (watcher re-attached).
    env.createFileAtomically(preferenceFilename, R"({
  "some/path": "external_after_save"
}
)");

    CHECK(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return !preferencesWereReloaded.notifications.empty();
    }));

    CHECK(
      preferencesWereReloaded.notifications
      == std::vector<std::vector<std::filesystem::path>>{{"some/path"}});

    auto value = std::string{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == "external_after_save");
  }

  SECTION("creating preference file from scratch attaches watcher for later external edits")
  {
    REQUIRE_FALSE(env.fileExists(preferenceFilename));

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 50ms};
    auto preferencesWereReloaded = Observer<std::vector<std::filesystem::path>>{
      preferenceStore.preferencesWereReloadedNotifier};

    preferenceStore.save("some/path", "created"s);

    REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return env.fileExists(preferenceFilename);
    }));

    CHECK_FALSE(checkAndWaitUntil(std::chrono::steady_clock::now() + 250ms, [&]() {
      return !preferencesWereReloaded.notifications.empty();
    }));

    env.createFileAtomically(preferenceFilename, R"({
  "some/path": "edited_externally"
}
)");

    CHECK(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return !preferencesWereReloaded.notifications.empty();
    }));

    auto value = std::string{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == "edited_externally");
  }

  SECTION("pending save is not clobbered by external file change before save timer fires")
  {
    env.createFile(preferenceFilename, R"({
  "some/path": "initial"
}
)");

    auto preferenceStore = QPreferenceStore{pathAsQString(preferenceFilePath), 400ms};
    auto preferencesWereReloaded = Observer<std::vector<std::filesystem::path>>{
      preferenceStore.preferencesWereReloadedNotifier};

    preferenceStore.save("some/path", "pending_local"s);

    // Trigger an external file change while the save timer is active
    env.createFileAtomically(preferenceFilename, R"({
  "some/path": "stale_external"
}
)");

    // Process events while save timer is still pending, then wait for save to flush
    REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
      return env.loadFile(preferenceFilename).find("pending_local") != std::string::npos;
    }));

    auto value = std::string{};
    CHECK(preferenceStore.load("some/path", value));
    CHECK(value == "pending_local");
    CHECK(preferencesWereReloaded.notifications.empty());
  }

  SECTION("transient file-access failure does not permanently disable subsequent saves")
  {
    // Cause initial loadCache() to encounter FileAccessError (directory at file path)
    env.createDirectory(preferenceFilename);

    auto reportedErrors = std::vector<QString>{};
    {
      auto preferenceStore = QPreferenceStore{
        pathAsQString(preferenceFilePath), 10ms, [&](const QString& message) {
          reportedErrors.push_back(message);
        }};

      // Initial loadCache() failed and reported the read error synchronously
      REQUIRE(reportedErrors.size() == 1u);

      // Trigger a failing save attempt while the blocker directory is still in place
      preferenceStore.save("some/path", "first_attempt"s);
      REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
        return reportedErrors.size() >= 2u;
      }));

      // Remove the transient blocker; dirty cache must flush cleanly on shutdown or next save
      std::filesystem::remove(preferenceFilePath);
      preferenceStore.save("some/path", "recovered"s);

      REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
        return std::filesystem::is_regular_file(preferenceFilePath)
               && env.loadFile(preferenceFilename).find("recovered") != std::string::npos;
      }));

      auto value = std::string{};
      CHECK(preferenceStore.load("some/path", value));
      CHECK(value == "recovered");
      CHECK(reportedErrors.size() == 2u);
    }

    // Verify dirty cache after a failed save also flushes on store destruction once unblocked
    std::filesystem::remove(preferenceFilePath);
    env.createDirectory(preferenceFilename);
    reportedErrors.clear();
    {
      auto preferenceStore = QPreferenceStore{
        pathAsQString(preferenceFilePath), 10ms, [&](const QString& message) {
          reportedErrors.push_back(message);
        }};
      REQUIRE(reportedErrors.size() == 1u);

      preferenceStore.save("some/path", "flushed_on_destroy"s);
      REQUIRE(checkAndWaitUntil(std::chrono::steady_clock::now() + 10s, [&]() {
        return reportedErrors.size() >= 2u;
      }));

      // Unblock before destruction without calling save() again: dirty cache flushes in dtor
      std::filesystem::remove(preferenceFilePath);
    }

    REQUIRE(std::filesystem::is_regular_file(preferenceFilePath));
    CHECK(
      env.loadFile(preferenceFilename).find("flushed_on_destroy") != std::string::npos);
  }

  SECTION("lock file")
  {
    // ensure that a lock file can be created in a directory with non-ASCII characters
#if defined(Q_OS_WIN)
    const auto lockFilePath =
      getFixtureRoot() / LR"(test\Кристиян\ぁ\preferences-v2.json.lck)";
#else
    const auto lockFilePath =
      getFixtureRoot() / R"(test/Кристиян/ぁ/preferences-v2.json.lck)";
#endif
    std::filesystem::create_directories(lockFilePath.parent_path());

    auto lockFile = QLockFile{pathAsQPath(lockFilePath)};
    CHECK(lockFile.lock());
  }
}

} // namespace tb::ui
