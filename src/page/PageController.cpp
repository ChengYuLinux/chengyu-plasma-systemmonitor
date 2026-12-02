/*
 * SPDX-FileCopyrightText: 2025 Arjen Hiemstra <ahiemstra@heimr.nl>
 *
 * SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
 */

#include "PageController.h"

#include "FaceLoader.h"
#include "PageManager.h"

#include "systemmonitor.h"

#include <QStandardPaths>
#include <algorithm>

using namespace Qt::StringLiterals;

namespace fs = std::filesystem;

QList<FaceLoader *> findFaceLoaders(PageDataObject *data)
{
    QList<FaceLoader *> result;
    if (data->faceLoader()) {
        result.append(data->faceLoader());
    }

    const auto children = data->children();
    for (auto child : children) {
        result.append(findFaceLoaders(child));
    }

    return result;
}

PageController::PageController(QObject *parent)
    : QObject(parent)
{
    connect(Configuration::self(), &Configuration::hiddenPagesChanged, this, &PageController::hiddenChanged);
}

std::filesystem::path PageController::path() const
{
    return m_path;
}

QString PageController::fileName() const
{
    return QString::fromStdString(m_path.filename());
}

PageDataObject *PageController::data() const
{
    return m_data;
}

bool PageController::isHidden() const
{
    return Configuration::self()->hiddenPages().contains(fileName());
}

bool PageController::isOutdated() const
{
    return m_outdated;
}

bool PageController::hasReplacedOutdated() const
{
    return m_replacedOutdated;
}

PageController::WriteableState PageController::writeableState() const
{
    return m_writeableState;
}

KSharedConfig::Ptr PageController::config() const
{
    return m_config;
}

bool PageController::isModified()
{
    if (m_writeableState == WriteableState::NotWriteable) {
        return false;
    }

    if (m_data->dirty()) {
        return true;
    }

    return false;
}

bool PageController::forceSaveOnDestroy()
{
    const auto faceLoaders = findFaceLoaders(m_data);
    return std::ranges::any_of(faceLoaders, [](auto faceLoader) {
        return faceLoader->forceSaveOnDestroy();
    });
}

bool PageController::load()
{
    KSharedConfig::Ptr config;
    if (m_version > 0) {
        // For newer pages, don't use cascade as that leads to corrupted pages when the page structure
        // changes too much.
        config = KSharedConfig::openConfig(QString::fromStdString(m_path), KConfig::SimpleConfig);
    } else {
        config = KSharedConfig::openConfig(fileName(), KConfig::CascadeConfig, QStandardPaths::AppDataLocation);
    }

    m_config = KSharedConfig::openConfig(QString{}, KConfig::SimpleConfig);
    // To prevent KConfig from trying to write to read-only files we need a
    // KConfig object that points to a writable location. Ideally we'd use a
    // purely in-memory config object for this, but KSharedConfig does not handle
    // those well, effectively sharing all data between different instances of
    // in-memory files. While that can be fixed by not using KSharedConfig here,
    // SensorFaceController uses KConfigLoader which indirectly uses
    // KSharedConfig, despite what its API suggests. To workaround all this mess,
    // just create a temporary file that gets deleted whenever a different file
    // is loaded or we close the application.
    m_temporaryConfigFile = std::make_unique<QTemporaryFile>();
    if (!m_temporaryConfigFile->open()) {
        return false;
    }
    m_config = KSharedConfig::openConfig(m_temporaryConfigFile->fileName(), KConfig::SimpleConfig);

    const auto groups = config->groupList();
    for (auto groupName : groups) {
        auto group = m_config->group(groupName);
        copyGroupContents(config->group(groupName), group, EmptyEntries::Exclude);
    }

    // The application can save a local copy of a factory page. Adopt new optional
    // sensor metadata for unchanged charts while retaining the saved page data.
    if (m_path.parent_path() == PageManager::writeablePagePath()) {
        const auto candidates = QStandardPaths::locateAll(QStandardPaths::AppDataLocation, fileName());
        const auto factoryPath = std::ranges::find_if(candidates, [this](const QString &path) {
            return fs::path(path.toStdString()) != m_path;
        });
        if (factoryPath != candidates.end()) {
            const KConfig factory(*factoryPath, KConfig::SimpleConfig);
            for (const auto &name : groups) {
                auto saved = m_config->group(name).group("Sensors");
                const auto defaults = factory.group(name).group("Sensors");
                if (!defaults.hasKey("optionalSensorIds") || saved.hasKey("optionalSensorIds")) {
                    continue;
                }
                constexpr const char *sensorKeys[] = {"highPrioritySensorIds", "lowPrioritySensorIds", "totalSensors"};
                const bool sameSensors = std::ranges::all_of(sensorKeys, [&](const char *key) {
                    return saved.readEntry(key, QString{}) == defaults.readEntry(key, QString{});
                });
                if (sameSensors) {
                    saved.writeEntry("optionalSensorIds", defaults.readEntry("optionalSensorIds", QString{}));
                }
            }
        }
    }

    m_version = m_config->group(u"page"_s).readEntry("version", 0);

    if (m_data) {
        m_data->deleteLater();
    }

    m_data = new PageDataObject(this, fileName(), this);
    auto result = m_data->load(*m_config, u"page"_s);

    Q_EMIT loaded();

    return result;
}

bool PageController::save(const fs::path &path)
{
    auto p = path;
    if (p.empty()) {
        if (m_path.parent_path() != PageManager::writeablePagePath()) {
            m_path = PageManager::writeablePagePath() / m_path.filename();
            setWriteableState(WriteableState::LocalChanges);
        }

        p = m_path;
    }

    KSharedConfig::Ptr config = KSharedConfig::openConfig(QString::fromStdString(p), KConfig::SimpleConfig);
    auto group = config->group(u"page"_s);
    if (!m_data->save(*config, group)) {
        qWarning() << "Could not save page" << fileName();
        return false;
    }
    config->group("page").writeEntry("version", PageManager::CurrentPageVersion);
    config->sync();

    Q_EMIT saved();

    return true;
}

bool PageController::save(const QUrl &path)
{
    return save(fs::path(path.toLocalFile().toStdString()));
}

bool PageController::upgrade(PageChanges changes)
{
    if (m_writeableState != WriteableState::LocalChanges) {
        qWarning() << "Tried upgrading a page that does not have local changes";
        return false;
    }

    if (changes == PageChanges::KeepChanges) {
        if (!save()) {
            return false;
        }
    } else {
        std::error_code error;
        fs::remove(PageManager::writeablePagePath() / m_path.filename(), error);
        if (error) {
            qWarning() << "Could not remove local data for page" << fileName() << error.message();
            return false;
        }

        m_path = fs::path(QStandardPaths::locate(QStandardPaths::AppDataLocation, fileName()).toStdString());
    }

    auto config = KSharedConfig::openConfig(QString::fromStdString(m_path), KConfig::SimpleConfig);
    if (!config->isConfigWritable(false)) {
        setWriteableState(WriteableState::NotWriteable);
    }

    m_outdated = false;
    Q_EMIT outdatedChanged();

    m_data->reset();
    return m_data->load(*config, u"page"_s);
}

void PageController::reset()
{
    m_data->reset();
    load();
}

void PageController::copyGroupContents(const KConfigGroup &from, KConfigGroup &to, EmptyEntries emptyEntries)
{
    // Note that this is different from KConfigGroup::copyTo as that doesn't do
    // recursive copy.

    const auto entries = from.entryMap();
    for (auto [key, value] : entries.asKeyValueRange()) {
        if (emptyEntries == EmptyEntries::Exclude && value.isEmpty()) {
            continue;
        }

        to.writeEntry(key, value);
    }

    const auto groups = from.groupList();
    for (auto groupName : groups) {
        auto fromGroup = from.group(groupName);
        auto toGroup = to.group(groupName);
        copyGroupContents(fromGroup, toGroup, emptyEntries);
    }
}

void PageController::setWriteableState(WriteableState newState)
{
    if (newState == m_writeableState) {
        return;
    }

    m_writeableState = newState;
    Q_EMIT writeableStateChanged();
}

#include "moc_PageController.cpp"
