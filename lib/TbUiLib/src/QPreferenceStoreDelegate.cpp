/*
 Copyright (C) 2025 Kristian Duske
 Copyright (C) 2019 Eric Wasylishen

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

#include "ui/QPreferenceStoreDelegate.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QKeySequence>
#include <QLockFile>
#include <QMessageBox>
#include <QSaveFile>
#include <QTimer>

#include "base/Macros.h"
#include "ui/KeyboardShortcutUtils.h"
#include "ui/QKeySequenceUtils.h"
#include "ui/QPathUtils.h"

#include "kd/ranges/to.h"
#include "kd/set_temp.h"

#include <ranges>
#include <unordered_map>

namespace tb::ui
{
namespace
{

std::vector<std::filesystem::path> changedKeysForMapDiff(
  const std::unordered_map<std::filesystem::path, QJsonValue>& before,
  const std::unordered_map<std::filesystem::path, QJsonValue>& after)
{
  auto result = std::vector<std::filesystem::path>{};

  // removes
  for (const auto& [k, v] : before)
  {
    unused(v);
    if (after.find(k) == after.end())
    {
      // removal
      result.push_back(k);
    }
  }

  // adds/updates
  for (auto& [k, v] : after)
  {
    auto beforeIt = before.find(k);
    if (beforeIt == before.end())
    {
      // add
      result.push_back(k);
    }
    else
    {
      // check for update?
      if (beforeIt->second != v)
      {
        result.push_back(k);
      }
    }
  }

  return result;
}

} // namespace

QPreferenceStoreDelegate::QPreferenceStoreDelegate(
  QString preferenceFilePath,
  std::chrono::milliseconds saveDelay,
  ErrorHandler errorHandler)
  : m_preferenceFilePath{std::move(preferenceFilePath)}
  , m_saveTimer{new QTimer{this}}
  , m_fileSystemWatcher{new QFileSystemWatcher{this}}
  , m_errorHandler{std::move(errorHandler)}
{
  m_saveTimer->setSingleShot(true);
  m_saveTimer->setInterval(saveDelay);
  // Qt::CoarseTimer (the default) may fire up to 5% early to align with other pending
  // timers, which made the "preferences are saved after a delay" tests flaky on Windows,
  // where the effective inaccuracy is even larger
  m_saveTimer->setTimerType(Qt::PreciseTimer);

  connect(m_saveTimer, &QTimer::timeout, this, [&]() {
    qDebug() << "Saving preferences after timeout";
    saveChangesImmediately();
  });

  connect(
    m_fileSystemWatcher,
    &QFileSystemWatcher::fileChanged,
    this,
    &QPreferenceStoreDelegate::onFileChanged);

  if (auto* app = QCoreApplication::instance())
  {
    connect(
      app,
      &QCoreApplication::aboutToQuit,
      this,
      &QPreferenceStoreDelegate::flushPendingChangesForShutdown);
  }

  loadCache();
  watchPreferenceFile();
}

QPreferenceStoreDelegate::~QPreferenceStoreDelegate()
{
  m_destroying = true;
  flushPendingChangesForShutdown();
  delete m_activeErrorDialog.data();
  m_activeErrorDialog.clear();
}

bool QPreferenceStoreDelegate::load(const std::filesystem::path& path, bool& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isBool())
    {
      value = jsonValue.toBool();
      return true;
    }
  }

  return false;
}

bool QPreferenceStoreDelegate::load(const std::filesystem::path& path, int& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isDouble())
    {
      value = static_cast<int>(jsonValue.toDouble());
      return true;
    }
  }

  return false;
}

bool QPreferenceStoreDelegate::load(const std::filesystem::path& path, float& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isDouble())
    {
      value = static_cast<float>(jsonValue.toDouble());
      return true;
    }
  }

  return false;
}

bool QPreferenceStoreDelegate::load(const std::filesystem::path& path, std::string& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isString())
    {
      value = jsonValue.toString().toStdString();
      return true;
    }
  }

  return false;
}

bool QPreferenceStoreDelegate::load(
  const std::filesystem::path& path, std::filesystem::path& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isString())
    {
      value = pathFromQString(jsonValue.toString());
      return true;
    }
  }

  return false;
}

bool QPreferenceStoreDelegate::load(const std::filesystem::path& path, Color& value)
{
  auto str = std::string{};
  if (load(path, str))
  {
    return Color::parse(str) | kdl::transform([&](const auto& color) {
             value = color;
             return true;
           })
           | kdl::transform_error([](const auto&) { return false; }) | kdl::value();
  }

  return false;
}

bool QPreferenceStoreDelegate::load(
  const std::filesystem::path& path, std::vector<KeySequence>& value)
{
  if (const auto iValue = m_cache.find(path); iValue != m_cache.end())
  {
    const auto& jsonValue = iValue->second;
    if (jsonValue.isArray())
    {
      const auto jsonArray = jsonValue.toArray();
      if (std::ranges::all_of(jsonArray, [](const auto& x) { return x.isString(); }))
      {
        value =
          jsonArray | std::views::transform([](const auto& x) {
            return QKeySequence::fromString(x.toString(), QKeySequence::PortableText);
          })
          | std::views::filter(isSupportedShortcut)
          | std::views::transform(fromQKeySequence) | kdl::ranges::to<std::vector>();
        return true;
      }
    }
    else if (jsonValue.isString())
    {
      // fallback for legacy preference files
      if (const auto keySequence =
            QKeySequence::fromString(jsonValue.toString(), QKeySequence::PortableText);
          isSupportedShortcut(keySequence))
      {
        value.push_back(fromQKeySequence(keySequence));
      }
      return true;
    }
  }

  return false;
}

void QPreferenceStoreDelegate::save(const std::filesystem::path& path, const bool value)
{
  m_cache[path] = QJsonValue{value};
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::save(const std::filesystem::path& path, const float value)
{
  m_cache[path] = QJsonValue{static_cast<double>(value)};
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::save(const std::filesystem::path& path, const int value)
{
  m_cache[path] = QJsonValue{value};
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::save(
  const std::filesystem::path& path, const std::string& value)
{
  m_cache[path] = QJsonValue{QString::fromStdString(value)};
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::save(
  const std::filesystem::path& path, const std::filesystem::path& value)
{
  m_cache[path] = QJsonValue{pathAsQString(value)};
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::save(const std::filesystem::path& path, const Color& value)
{
  save(path, value.toString());
}

void QPreferenceStoreDelegate::save(
  const std::filesystem::path& path, const std::vector<KeySequence>& value)
{
  auto jsonArray = QJsonArray{};
  for (const auto& keySequence : value)
  {
    jsonArray.push_back(
      QJsonValue{toQKeySequence(keySequence).toString(QKeySequence::PortableText)});
  }

  m_cache[path] = std::move(jsonArray);
  triggerSaveChanges();
}

void QPreferenceStoreDelegate::watchPreferenceFile()
{
  if (m_destroying || !m_fileSystemWatcher)
  {
    return;
  }

  if (
    QFileInfo::exists(m_preferenceFilePath)
    && !m_fileSystemWatcher->files().contains(m_preferenceFilePath))
  {
    m_fileSystemWatcher->addPath(m_preferenceFilePath);
  }
}

void QPreferenceStoreDelegate::onFileChanged(const QString& /* changedPath */)
{
  if (m_fileReadWriteDisabled || m_isSaving || m_destroying)
  {
    return;
  }

  // Re-attach the watch if atomic replace (e.g. QSaveFile::commit) dropped the file path.
  watchPreferenceFile();

  // Do not let a stale/external fileChanged notification clobber unsaved in-memory edits.
  if (m_saveTimer->isActive() || m_cacheDirty)
  {
    return;
  }

  // Ignore a single queued watcher notification echoing our own most recent save, then
  // clear the stamp so any later same-size external write is never accidentally skipped.
  const auto info = QFileInfo{m_preferenceFilePath};
  if (
    info.exists() && m_lastSavedSize >= 0 && m_lastSavedMtime.isValid()
    && info.size() == m_lastSavedSize && info.lastModified() == m_lastSavedMtime)
  {
    m_lastSavedSize = -1;
    m_lastSavedMtime = {};
    return;
  }

  qDebug() << "Loading preferences after file change";
  loadCache();
}

void QPreferenceStoreDelegate::loadCache()
{
  if (m_fileReadWriteDisabled)
  {
    return;
  }

  const auto previousCache = m_cache;

  // Reload m_cache
  readPreferencesFromFile(m_preferenceFilePath)
    | kdl::transform([&](auto valueCache) {
        m_cache = std::move(valueCache);
        m_cacheDirty = false;
        m_lastSavedMtime = {};
        m_lastSavedSize = -1;
      })
    | kdl::transform_error(kdl::overload(
      [&](const PreferenceErrors::FileAccessError&) {
        // This happens e.g. if a transient sharing violation or permission issue prevents
        // reading m_preferenceFilePath. Do not permanently brick future reads/writes.
        showTransientError(
          tr("A file IO error occurred while attempting to read the preference file:"),
          tr("ensure the file is readable"));
      },
      [&](const PreferenceErrors::LockFileError&) {
        // This happens if the lock file couldn't be acquired.
        showTransientError(
          tr("Could not acquire lock file for reading the preference file:"),
          tr("check for stale lock files"));
      },
      [&](const PreferenceErrors::JsonParseError&) {
        showErrorAndDisableFileReadWrite(
          tr("A JSON parsing error occurred while reading the preference file:"),
          tr("fix the JSON, or backup and delete the file"));
      },
      [&](const PreferenceErrors::NoFilePresent&) {
        m_cache = {};
        m_cacheDirty = false;
        m_lastSavedMtime = {};
        m_lastSavedSize = -1;
      }));

  const auto changedPreferencePaths = changedKeysForMapDiff(previousCache, m_cache);
  if (!changedPreferencePaths.empty())
  {
    preferencesWereReloadedNotifier(changedPreferencePaths);
  }
}

void QPreferenceStoreDelegate::triggerSaveChanges()
{
  m_cacheDirty = true;

  if (m_saveTimer->isActive())
  {
    m_saveTimer->stop();
  }

  if (!m_fileReadWriteDisabled)
  {
    m_saveTimer->start();
  }
}

void QPreferenceStoreDelegate::flushPendingChangesForShutdown()
{
  if ((m_saveTimer->isActive() || m_cacheDirty) && !m_fileReadWriteDisabled)
  {
    m_saveTimer->stop();
    saveChangesImmediately(false);
  }
}

void QPreferenceStoreDelegate::saveChangesImmediately(const bool retryTransientErrors)
{
  if (m_fileReadWriteDisabled)
  {
    return;
  }

  const auto savingGuard = kdl::set_temp{m_isSaving, true};

  if (
    m_fileSystemWatcher && m_fileSystemWatcher->files().contains(m_preferenceFilePath))
  {
    m_fileSystemWatcher->removePath(m_preferenceFilePath);
  }

  writePreferencesToFile(m_preferenceFilePath, m_cache, retryTransientErrors)
    | kdl::transform([&]() {
        m_cacheDirty = false;
        const auto info = QFileInfo{m_preferenceFilePath};
        if (info.exists())
        {
          m_lastSavedMtime = info.lastModified();
          m_lastSavedSize = info.size();
        }
      })
    | kdl::transform_error(kdl::overload(
      [&](const PreferenceErrors::FileAccessError&) {
        // Transient sharing/access errors should not permanently disable saving for the
        // rest of the session.
        showTransientError(
          tr("A file IO error occurred while attempting to write the preference file:"),
          tr("ensure the file is writable"));
      },
      [&](const PreferenceErrors::LockFileError&) {
        // This happens if the lock file couldn't be acquired.
        showTransientError(
          tr("Could not acquire lock file for writing the preference file:"),
          tr("check for stale lock files"));
      }));

  // Re-attach the watcher after atomic replace so subsequent external edits reload.
  watchPreferenceFile();
}

void QPreferenceStoreDelegate::showTransientError(
  const QString& reason, const QString& suggestion)
{
  const auto message =
    tr(
      "%1\n\n"
      "%2\n\nPlease check the file (%3) and try again.")
      .arg(reason)
      .arg(m_preferenceFilePath)
      .arg(suggestion);

  showErrorDialog(message);
}

void QPreferenceStoreDelegate::showErrorAndDisableFileReadWrite(
  const QString& reason, const QString& suggestion)
{
  m_fileReadWriteDisabled = true;

  const auto message =
    tr(
      "%1\n\n"
      "%2\n\nPlease correct the problem (%3) and restart TrenchBroom.\n"
      "Further settings changes will not be saved this session.")
      .arg(reason)
      .arg(m_preferenceFilePath)
      .arg(suggestion);

  showErrorDialog(message);
}

void QPreferenceStoreDelegate::showErrorDialog(const QString& message)
{
  if (m_errorHandler)
  {
    m_errorHandler(message);
    return;
  }

  if (m_destroying || QCoreApplication::closingDown())
  {
    return;
  }

  QTimer::singleShot(0, this, [this, message]() {
    if (m_destroying || QCoreApplication::closingDown() || m_activeErrorDialog)
    {
      return;
    }

    auto* dialog = new QMessageBox{
      QMessageBox::Icon::Critical, tr("TrenchBroom"), message, QMessageBox::Ok};
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::ApplicationModal);
    m_activeErrorDialog = dialog;
    dialog->open();
  });
}

} // namespace tb::ui
