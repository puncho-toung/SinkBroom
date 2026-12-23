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

#include "ui/QPreferenceStoreUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QKeySequence>
#include <QLockFile>
#include <QMessageBox>
#include <QSaveFile>
#include <QTimer>

#include "ui/QPathUtils.h"

#include "kd/reflection_impl.h"

#include <array>
#include <chrono>
#include <memory>
#include <ostream>
#include <thread>

namespace tb::ui
{
namespace
{

constexpr auto TransientIoRetryDelays = std::array<std::chrono::milliseconds, 4>{
  std::chrono::milliseconds{15},
  std::chrono::milliseconds{30},
  std::chrono::milliseconds{60},
  std::chrono::milliseconds{120},
};

Result<
  std::unique_ptr<QLockFile>,
  PreferenceErrors::FileAccessError,
  PreferenceErrors::LockFileError>
getLockFile(const QString& preferenceFilePath)
{
  // Ensure that the containing folder exists
  auto dir = QFileInfo{preferenceFilePath}.dir();
  if (!QDir{}.mkpath(dir.path()))
  {
    return PreferenceErrors::FileAccessError{};
  }

  auto lockFile = std::make_unique<QLockFile>(preferenceFilePath + ".lck");
  if (!lockFile->lock())
  {
    return PreferenceErrors::LockFileError{};
  }

  return lockFile;
}

} // namespace

namespace PreferenceErrors
{

kdl_reflect_impl(NoFilePresent);
kdl_reflect_impl(FileAccessError);
kdl_reflect_impl(LockFileError);

bool JsonParseError::operator==(const JsonParseError& other) const
{
  return jsonError.offset == other.jsonError.offset
         && jsonError.error == other.jsonError.error;
}

std::ostream& operator<<(std::ostream& lhs, const JsonParseError& rhs)
{
  return lhs << rhs.jsonError.errorString().toStdString();
}

} // namespace PreferenceErrors

ReadPreferencesResult parsePreferencesFromJson(const QByteArray& jsonData)
{
  auto error = QJsonParseError{};
  const auto document = QJsonDocument::fromJson(jsonData, &error);

  if (error.error != QJsonParseError::NoError || !document.isObject())
  {
    return PreferenceErrors::JsonParseError{error};
  }

  const auto object = document.object();
  auto result = PreferenceValues{};
  for (auto it = object.constBegin(); it != object.constEnd(); ++it)
  {
    result[pathFromQString(it.key())] = it.value();
  }
  return result;
}

QByteArray writePreferencesToJson(const PreferenceValues& preferenceValues)
{
  auto rootObject = QJsonObject{};
  for (const auto& [path, preferenceValue] : preferenceValues)
  {
    rootObject[pathAsGenericQString(path)] = preferenceValue;
  }

  auto document = QJsonDocument{rootObject};
  return document.toJson(QJsonDocument::Indented);
}

ReadPreferencesResult readPreferencesFromFile(const QString& path)
{
  return getLockFile(path) | kdl::and_then([&](auto lockFile) -> ReadPreferencesResult {
           const auto info = QFileInfo{path};
           if (!info.exists())
           {
             lockFile->unlock();
             return PreferenceErrors::NoFilePresent{};
           }
           if (info.isDir())
           {
             lockFile->unlock();
             return PreferenceErrors::FileAccessError{};
           }

           for (size_t attempt = 0; attempt <= TransientIoRetryDelays.size(); ++attempt)
           {
             auto file = QFile{path};
             if (!file.exists())
             {
               lockFile->unlock();
               return PreferenceErrors::NoFilePresent{};
             }

             if (file.open(QIODevice::ReadOnly | QIODevice::Text))
             {
               const auto contents = file.readAll();
               file.close();
               lockFile->unlock();
               return parsePreferencesFromJson(contents);
             }

             if (attempt < TransientIoRetryDelays.size())
             {
               std::this_thread::sleep_for(TransientIoRetryDelays[attempt]);
             }
           }

           lockFile->unlock();
           return PreferenceErrors::FileAccessError{};
         });
}


WritePreferencesResult writePreferencesToFile(
  const QString& path,
  const PreferenceValues& preferenceValues,
  const bool retryTransientErrors)
{
  const auto json = writePreferencesToJson(preferenceValues);

  return getLockFile(path) | kdl::and_then([&](auto lockFile) -> WritePreferencesResult {
           if (QFileInfo{path}.isDir())
           {
             lockFile->unlock();
             return PreferenceErrors::FileAccessError{};
           }

           const size_t maxRetryCount =
             retryTransientErrors ? TransientIoRetryDelays.size() : 0u;
           for (size_t attempt = 0; attempt <= maxRetryCount; ++attempt)
           {
             auto saveFile = QSaveFile{path};
             if (saveFile.open(QIODevice::WriteOnly))
             {
               const auto written = saveFile.write(json);
               if (written == static_cast<qint64>(json.size()) && saveFile.commit())
               {
                 lockFile->unlock();
                 return kdl::void_success;
               }
               saveFile.cancelWriting();
             }

             if (attempt < maxRetryCount)
             {
               std::this_thread::sleep_for(TransientIoRetryDelays[attempt]);
             }
           }

           lockFile->unlock();
           return PreferenceErrors::FileAccessError{};
         });
}

} // namespace tb::ui
