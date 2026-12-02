/*
 * SPDX-FileCopyrightText: 2020 Arjen Hiemstra <ahiemstra@heimr.nl>
 *
 * SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
 */

#include "FaceLoader.h"

#include "PageController.h"

#include <QJsonArray>
#include <QJsonDocument>

using namespace Qt::StringLiterals;
using namespace KSysGuard;

QHash<QString, QPointer<KSysGuard::SensorFaceController>> FaceLoader::s_faceCache;

FaceLoader::FaceLoader(QObject *parent)
    : QObject(parent)
{
}

FaceLoader::~FaceLoader()
{
    if (m_dataObject) {
        m_dataObject->setFaceLoader(nullptr);
    }

    if (m_oldController) {
        m_oldController->deleteLater();
    }
}

PageDataObject *FaceLoader::dataObject() const
{
    return m_dataObject;
}

void FaceLoader::setDataObject(PageDataObject *newDataObject)
{
    if (newDataObject == m_dataObject) {
        return;
    }

    if (m_faceController) {
        m_faceController->disconnect(m_dataObject);
        m_faceController->disconnect(this);
    }

    if (m_dataObject) {
        m_dataObject->setFaceLoader(nullptr);
    }

    m_dataObject = newDataObject;
    m_optionalSensors.clear();

    if (m_dataObject) {
        m_dataObject->setFaceLoader(this);

        auto faceConfig = m_dataObject->value(QStringLiteral("face")).toString();
        if (faceConfig.isEmpty()) {
            faceConfig = QStringLiteral("Face-%1").arg(reinterpret_cast<quintptr>(this));
            m_dataObject->insert(QStringLiteral("face"), faceConfig);
            Q_EMIT m_dataObject->valueChanged(QStringLiteral("face"), faceConfig);
        }

        auto configGroup = m_dataObject->controller()->config()->group(faceConfig);
        const auto optionalIds = QJsonDocument::fromJson(configGroup.group("Sensors").readEntry("optionalSensorIds", QByteArray{})).array();
        for (const auto &id : optionalIds) {
            m_optionalSensors.append(id.toString());
        }

        auto cacheName = m_dataObject->fileName() + u"_"_s + faceConfig;
        if (s_faceCache.contains(cacheName)) {
            m_faceController = s_faceCache.value(cacheName);

            if (!m_faceController) {
                s_faceCache.remove(cacheName);
            }
        }

        if (!m_faceController) {
            m_faceController = new SensorFaceController(configGroup, qmlEngine(this), qmlEngine(this));
            m_faceController->setShouldSync(false);
            s_faceCache.insert(cacheName, m_faceController);
        }

        connect(m_faceController, &SensorFaceController::faceIdChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::titleChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::showTitleChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::totalSensorsChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::highPrioritySensorIdsChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::lowPrioritySensorIdsChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::sensorColorsChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::sensorLabelsChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::updateRateLimitChanged, m_dataObject, &PageDataObject::markDirty);
        connect(m_faceController, &SensorFaceController::missingSensorsChanged, this, &FaceLoader::sensorAvailabilityChanged);
        connect(m_faceController, &SensorFaceController::sensorsChanged, this, &FaceLoader::sensorAvailabilityChanged);

        Q_EMIT controllerChanged();
    }

    if (m_oldController) {
        delete m_oldController;
        m_oldController = nullptr;
    }

    Q_EMIT dataObjectChanged();
    Q_EMIT sensorAvailabilityChanged();
}

SensorFaceController *FaceLoader::controller() const
{
    return m_faceController;
}

QStringList FaceLoader::requiredMissingSensors() const
{
    QStringList missing;
    if (m_faceController) {
        for (const auto &id : m_faceController->missingSensors()) {
            const auto sensor = id.toString();
            if (!m_optionalSensors.contains(sensor) && !missing.contains(sensor)) {
                missing.append(sensor);
            }
        }
    }
    return missing;
}

bool FaceLoader::optionalSensorsUnavailable() const
{
    if (!m_faceController || m_optionalSensors.isEmpty() || !m_faceController->highPrioritySensorIds().isEmpty()
        || !m_faceController->lowPrioritySensorIds().isEmpty() || !m_faceController->totalSensors().isEmpty()) {
        return false;
    }
    const auto missing = m_faceController->missingSensors();
    return !missing.isEmpty() && requiredMissingSensors().isEmpty();
}

void FaceLoader::save(const KConfigBase &config)
{
    if (!m_faceController) {
        return;
    }

    auto toGroup = config.group(m_dataObject->value(u"face"_s).toString());
    PageController::copyGroupContents(m_faceController->configGroup(), toGroup, PageController::EmptyEntries::Include);
}

void FaceLoader::reset()
{
    auto faceConfig = m_dataObject->value(QStringLiteral("face")).toString();
    auto cacheName = m_dataObject->fileName() + u"_"_s + faceConfig;
    if (s_faceCache.contains(cacheName)) {
        s_faceCache.remove(cacheName);
    }

    // Deleting the controller here, even when using deleteLater will trigger a
    // crash in the QML runtime because it still has references to the object
    // that do not get cleared. So instead, only delete it once we have a new
    // face controller.
    m_oldController = m_faceController;
    m_faceController = nullptr;
}

bool FaceLoader::forceSaveOnDestroy() const
{
    if (!m_faceController) {
        return false;
    }

    return m_faceController->forceSaveOnDestroy();
}

#include "moc_FaceLoader.cpp"
