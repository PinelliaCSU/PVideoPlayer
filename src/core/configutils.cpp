#include "configutils.h"
#include "medialocator.h"
#include <algorithm>
#include <QSettings>
#include <QDir>
#include <QStandardPaths>
#include "screenshotutils.h"
#include "settingsrepository.h"

namespace {
const  QString PLAYER_CONFIG_FILENAME = "player_config.ini";

QString configFilePath()
{
    QString configPath = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (configPath.isEmpty()) {
        configPath = QDir::homePath() + QDir::separator() + ".pvideo";
    }
    return configPath + QDir::separator() + PLAYER_CONFIG_FILENAME;
}

QSettingsRepository repository()
{
    return QSettingsRepository(configFilePath());
}
}

namespace ConfigUtils
{
void LoadVolume(double& volume)
{
    const QSettingsRepository settings = repository();
    volume = settings.value("volume/size", 0.5).toDouble();
}

void SaveVolume(double& volume)
{
    QSettingsRepository settings = repository();
    settings.setValue("volume/size", volume);
}

void LoadPlaylist(QStringList& playList)
{
    QSettings settings(configFilePath(), QSettings::IniFormat);
    playList = settings.value("playlist/files").toStringList();
    const auto end = std::remove_if(playList.begin(), playList.end(),
        [](const QString &locator) { return !MediaLocator::canPersist(locator); });
    if (end != playList.end()) {
        playList.erase(end, playList.end());
        settings.setValue("playlist/files", playList);
    }

    // Older versions stored full locators in resume records and history as well.
    settings.beginGroup("playback_pos");
    for (const auto &group : settings.childGroups()) {
        if (!MediaLocator::canPersist(settings.value(group + "/path").toString()))
            settings.remove(group);
    }
    settings.endGroup();
    LoadPlayHistory();
}

void SavePlaylist(QStringList& playList)
{
    QStringList storable;
    for (const auto &locator : playList) {
        if (MediaLocator::canPersist(locator)) storable.append(locator);
    }
    repository().setValue("playlist/files", storable);
}

void SavePlaybackPos(const QString& filePath, int seconds)
{
    if (!MediaLocator::canPersist(filePath)) return;
    QSettingsRepository settings = repository();
    // 使用文件路径的 hash 作为 key 前缀，避免路径中的特殊字符干扰 QSettings 的 key 解析
    QString key = QString("playback_pos/%1").arg(QString::number(qHash(filePath), 16));
    settings.setValue(key + "/path", filePath);
    settings.setValue(key + "/pos", seconds);
}

int LoadPlaybackPos(const QString& filePath)
{
    if (!MediaLocator::canPersist(filePath)) return -1;
    const QSettingsRepository settings = repository();
    QString key = QString("playback_pos/%1").arg(QString::number(qHash(filePath), 16));
    QString savedPath = settings.value(key + "/path").toString();
    // 验证路径匹配（防止 hash 碰撞）
    if (savedPath == filePath) {
        return settings.value(key + "/pos", -1).toInt();
    }
    return -1;
}

void ClearPlaybackPos(const QString& filePath)
{
    QSettingsRepository settings = repository();
    QString key = QString("playback_pos/%1").arg(QString::number(qHash(filePath), 16));
    settings.remove(key);
}

// ========== 播放历史 ==========

void SavePlayHistory(const QList<PlayHistoryItem>& history)
{
    QSettings settings(configFilePath(), QSettings::IniFormat);
    settings.beginGroup("play_history");
    settings.remove("");  // 清空旧数据
    settings.beginWriteArray("items");
    int index = 0;
    for (int i = 0; i < history.size(); ++i) {
        if (!MediaLocator::canPersist(history[i].filePath)) continue;
        settings.setArrayIndex(index++);
        settings.setValue("path", history[i].filePath);
        settings.setValue("pos", history[i].lastPosition);
        settings.setValue("dur", history[i].totalDuration);
        settings.setValue("time", history[i].lastPlayed);
    }
    settings.endArray();
    settings.endGroup();
}

QList<PlayHistoryItem> LoadPlayHistory()
{
    QList<PlayHistoryItem> history;
    QSettings settings(configFilePath(), QSettings::IniFormat);
    settings.beginGroup("play_history");
    int size = settings.beginReadArray("items");
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        PlayHistoryItem item;
        item.filePath      = settings.value("path").toString();
        item.lastPosition  = settings.value("pos", 0).toInt();
        item.totalDuration = settings.value("dur", 0).toInt();
        item.lastPlayed    = settings.value("time").toDateTime();
        if (!item.filePath.isEmpty() && MediaLocator::canPersist(item.filePath)) {
            history.append(item);
        }
    }
    settings.endArray();
    settings.endGroup();
    if (history.size() != size) SavePlayHistory(history);
    return history;
}

// ========== 截图 ==========

QString LoadScreenshotDir()
{
    const QSettingsRepository settings = repository();
    const QString saved = settings.value("screenshot/dir").toString();
    return saved.isEmpty() ? ScreenshotUtils::defaultDirectory() : saved;
}

void SaveScreenshotDir(const QString& dir)
{
    QSettingsRepository settings = repository();
    settings.setValue("screenshot/dir", dir);
}

QString LoadScreenshotFormat()
{
    const QSettingsRepository settings = repository();
    const QString format = settings.value("screenshot/format").toString().toLower();
    return format.isEmpty() ? QStringLiteral("png") : format;
}

void SaveScreenshotFormat(const QString& format)
{
    QSettingsRepository settings = repository();
    settings.setValue("screenshot/format", format.toLower());
}

bool LoadOpenScreenshotDir()
{
    const QSettingsRepository settings = repository();
    // 默认不自动打开文件夹，避免每次截图都弹出资源管理器
    return settings.value("screenshot/open_dir", false).toBool();
}

void SaveOpenScreenshotDir(bool open)
{
    QSettingsRepository settings = repository();
    settings.setValue("screenshot/open_dir", open);
}


} // namespace Config
