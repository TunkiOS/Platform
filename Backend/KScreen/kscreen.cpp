#include "TKPKScreen.h"

#ifdef TKP_KSCREEN
#include "TKPBackend.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QEventLoop>
#include <QGuiApplication>
#include <QIODevice>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QThread>
#include <QTimer>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusConnectionInterface>

#if __has_include(<KF6/KScreen/kscreen/config.h>)
#include <KF6/KScreen/kscreen/config.h>
#include <KF6/KScreen/kscreen/getconfigoperation.h>
#include <KF6/KScreen/kscreen/mode.h>
#include <KF6/KScreen/kscreen/output.h>
#include <KF6/KScreen/kscreen/screen.h>
#include <KF6/KScreen/kscreen/setconfigoperation.h>
#elif __has_include(<kscreen/config.h>)
#include <kscreen/config.h>
#include <kscreen/getconfigoperation.h>
#include <kscreen/mode.h>
#include <kscreen/output.h>
#include <kscreen/screen.h>
#include <kscreen/setconfigoperation.h>
#else
#error "The optional KScreen monitor provider requires KF6Screen development headers"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <vector>

namespace {

using KScreen::Config;
using KScreen::ConfigPtr;
using KScreen::ModePtr;
using KScreen::Output;
using KScreen::OutputPtr;

struct MonitorRecord {
    TKPMonitorID id;
    int output;
    std::map<QString, TKPMonitorModeID> modes;
};

std::unique_ptr<QGuiApplication> ownedApplication;
ConfigPtr currentConfig;
QByteArray currentSignature;
QString currentOwner;
std::map<QString, MonitorRecord> records;
uint64_t counter;
uint64_t revision;

QString outputKey(const OutputPtr &output) {
    // Name distinguishes connectors sharing an identical EDID. The hash
    // distinguishes hardware replaced on the same connector.
    return output->name() + QChar(0) + output->hashMd5();
}

QString kwinOwner() {
    auto *bus = QDBusConnection::sessionBus().interface();
    if (!bus)
        return {};
    auto owner = bus->serviceOwner(QStringLiteral("org.kde.KWin"));
    return owner.isValid() ? owner.value() : QString();
}

bool initializeQt() {
    if (qEnvironmentVariable("XDG_SESSION_TYPE") == QStringLiteral("x11"))
        return false;
    if (QCoreApplication::instance()) {
        auto *application = qobject_cast<QGuiApplication *>(QCoreApplication::instance());
        return application && application->thread() == QThread::currentThread() &&
               QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    }
    // Do not construct a Qt GUI application in an unrelated Wayland session.
    // The service's unique D-Bus owner is checked below before using KScreen.
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    const QString session = qEnvironmentVariable("XDG_SESSION_DESKTOP");
    if (!desktop.contains(QStringLiteral("KDE"), Qt::CaseInsensitive) &&
        !session.contains(QStringLiteral("KDE"), Qt::CaseInsensitive) &&
        qEnvironmentVariable("KDE_FULL_SESSION") != QStringLiteral("true"))
        return false;
    static int argc = 3;
    static char name[] = "TunkiPlatform";
    static char platform[] = "-platform";
    static char wayland[] = "wayland";
    static char *argv[] = {name, platform, wayland, nullptr};
    ownedApplication = std::make_unique<QGuiApplication>(argc, argv);
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}

struct OperationResult {
    bool accepted = false;
    ConfigPtr config;
};

OperationResult execute(KScreen::ConfigOperation *operation) {
    // KScreen asynchronously deletes operations after the finished signal.
    // Capture the result inside that signal and bound the nested event loop.
    QPointer<KScreen::ConfigOperation> pending(operation);
    QEventLoop eventLoop;
    QTimer timeout;
    timeout.setSingleShot(true);
    OperationResult result;
    QObject::connect(operation, &KScreen::ConfigOperation::finished, &eventLoop,
                     [&](KScreen::ConfigOperation *finished) {
                         result.accepted = !finished->hasError();
                         result.config = finished->config();
                         eventLoop.quit();
                     });
    QObject::connect(&timeout, &QTimer::timeout, &eventLoop, &QEventLoop::quit);
    timeout.start(4000);
    eventLoop.exec(QEventLoop::ExcludeUserInputEvents);
    if (pending)
        delete pending.data();
    return result;
}

ConfigPtr readConfig() {
    if (!initializeQt())
        return {};
    const auto result = execute(new KScreen::GetConfigOperation);
    return result.accepted ? result.config : ConfigPtr();
}

QByteArray signature(const ConfigPtr &config) {
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream << quint32(config->supportedFeatures().toInt());
    if (config->screen())
        stream << config->screen()->currentSize() << config->screen()->maxSize();
    for (const auto &output : config->connectedOutputs()) {
        stream << outputKey(output) << output->id() << output->isEnabled() << output->priority() << output->pos()
               << output->scale() << int(output->rotation()) << output->replicationSource() << output->currentModeId()
               << output->preferredModeId() << output->geometry();
        const auto modes = output->modes();
        stream << quint32(modes.size());
        for (const auto &mode : modes)
            stream << mode->id() << mode->size() << mode->refreshRate();
    }
    return bytes;
}

bool refresh() {
    if (!initializeQt())
        return false;
    QString owner = kwinOwner();
    if (owner.isEmpty()) {
        currentConfig.reset();
        currentOwner.clear();
        records.clear();
        return false;
    }
    ConfigPtr config = readConfig();
    if (!config)
        return false;
    QByteArray nextSignature = signature(config);
    if (owner != currentOwner)
        records.clear();
    if (!currentConfig || owner != currentOwner || nextSignature != currentSignature) {
        std::map<QString, MonitorRecord> next;
        for (const auto &output : config->connectedOutputs()) {
            QString key = outputKey(output);
            auto previous = records.find(key);
            MonitorRecord record = {previous == records.end() ? ++counter : previous->second.id, output->id(), {}};
            for (const auto &mode : output->modes())
                record.modes.emplace(mode->id(), ++counter);
            next.emplace(key, std::move(record));
        }
        records = std::move(next);
        revision = ++counter;
    }
    currentConfig = config;
    currentOwner = owner;
    currentSignature = nextSignature;
    return true;
}

TKPMonitorRotation rotationValue(Output::Rotation rotation) {
    switch (rotation) {
    case Output::Left:
        return kTKPMonitorRotation90;
    case Output::Inverted:
        return kTKPMonitorRotation180;
    case Output::Right:
        return kTKPMonitorRotation270;
    case Output::Flipped:
        return kTKPMonitorRotationFlipped;
    case Output::Flipped90:
        return kTKPMonitorRotationFlipped90;
    case Output::Flipped180:
        return kTKPMonitorRotationFlipped180;
    case Output::Flipped270:
        return kTKPMonitorRotationFlipped270;
    default:
        return kTKPMonitorRotationNormal;
    }
}

Output::Rotation nativeRotation(TKPMonitorRotation rotation) {
    switch (rotation) {
    case kTKPMonitorRotation90:
        return Output::Left;
    case kTKPMonitorRotation180:
        return Output::Inverted;
    case kTKPMonitorRotation270:
        return Output::Right;
    case kTKPMonitorRotationFlipped:
        return Output::Flipped;
    case kTKPMonitorRotationFlipped90:
        return Output::Flipped90;
    case kTKPMonitorRotationFlipped180:
        return Output::Flipped180;
    case kTKPMonitorRotationFlipped270:
        return Output::Flipped270;
    default:
        return Output::None;
    }
}

TKPMonitorCapabilities capabilities(const OutputPtr &output) {
    TKPMonitorCapabilities value = 0;
    if (!output->modes().isEmpty())
        value |= kTKPMonitorCapabilityModes;
    if (output->isEnabled())
        value |= kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;
    const auto features = currentConfig->supportedFeatures();
    if (features.testFlag(Config::Feature::Writable) && !output->modes().isEmpty()) {
        // KWin stores successful output changes. KScreen has no temporary
        // configuration selector, so only explicit persistent apply is offered.
        value |= kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
                 kTKPMonitorCapabilityConfigureRotation | kTKPMonitorCapabilityConfigureEnabled |
                 kTKPMonitorCapabilityPersistent;
        if (features.testFlag(Config::Feature::PrimaryDisplay))
            value |= kTKPMonitorCapabilityConfigurePrimary;
        if (features.testFlag(Config::Feature::PerOutputScaling))
            value |= kTKPMonitorCapabilityConfigureScale;
        if (features.testFlag(Config::Feature::OutputReplication))
            value |= kTKPMonitorCapabilityConfigureMirror;
    }
    return value;
}

const MonitorRecord *findRecord(TKPMonitorID id) {
    for (const auto &item : records)
        if (item.second.id == id)
            return &item.second;
    return nullptr;
}
TKPMonitorID outputIdentifier(int output) {
    for (const auto &item : records)
        if (item.second.output == output)
            return item.second.id;
    return 0;
}

// Plasma 6.3 mirrors a desktop through overlapping logical output rectangles.
// Different aspect ratios show a centered subset of the source desktop.
// Later versions also supply an explicit replication source.
bool replicationGeometry(const QRect &source, const QRect &destination) {
    if (!source.isValid() || !destination.isValid() || !source.contains(destination))
        return false;
    return std::abs(source.center().x() - destination.center().x()) <= 1 &&
           std::abs(source.center().y() - destination.center().y()) <= 1;
}

int replicationSource(const ConfigPtr &config, const OutputPtr &output) {
    if (output->replicationSource())
        return output->replicationSource();
    if (!output->isEnabled())
        return 0;
    int source = output->id();
    const QRect bounds = output->geometry();
    int64_t area = int64_t(bounds.width()) * bounds.height();
    for (const auto &candidate : config->connectedOutputs()) {
        const QRect geometry = candidate->geometry();
        if (!candidate->isEnabled() || !replicationGeometry(geometry, bounds))
            continue;
        int64_t candidateArea = int64_t(geometry.width()) * geometry.height();
        if (candidateArea > area || (candidateArea == area && candidate->id() < source)) {
            source = candidate->id();
            area = candidateArea;
        }
    }
    return source == output->id() ? 0 : source;
}

void destroy(const TKPMonitorSnapshot *snapshot) {
    if (!snapshot)
        return;
    for (size_t i = 0; i < snapshot->count; ++i) {
        free(const_cast<char *>(snapshot->monitors[i].name));
        free(const_cast<TKPMonitorMode *>(snapshot->monitors[i].modes));
    }
    free(const_cast<TKPMonitorInfo *>(snapshot->monitors));
    free(const_cast<TKPMonitorSnapshot *>(snapshot));
}

TKPStatus read(const TKPMonitorSnapshot **out) {
    if (!out)
        return kTKPStatusInvalid;
    if (!refresh())
        return kTKPStatusUnavailable;
    const auto outputs = currentConfig->connectedOutputs();
    auto *snapshot = static_cast<TKPMonitorSnapshot *>(calloc(1, sizeof(TKPMonitorSnapshot)));
    auto *entries = static_cast<TKPMonitorInfo *>(calloc(size_t(outputs.size()), sizeof(TKPMonitorInfo)));
    if (!snapshot || (!entries && !outputs.isEmpty())) {
        free(snapshot);
        free(entries);
        return kTKPStatusNoMemory;
    }
    snapshot->size = sizeof *snapshot;
    snapshot->revision = revision;
    snapshot->monitors = entries;
    snapshot->count = size_t(outputs.size());
    size_t index = 0;
    for (const auto &output : outputs) {
        TKPMonitorInfo &entry = entries[index++];
        const auto &record = records.at(outputKey(output));
        entry.size = sizeof entry;
        entry.identifier = record.id;
        entry.name = strdup(output->name().toUtf8().constData());
        if (!entry.name) {
            destroy(snapshot);
            return kTKPStatusNoMemory;
        }
        entry.kind = output->type() == Output::Panel ? kTKPMonitorKindBuiltIn : kTKPMonitorKindUnknown;
        entry.fields = kTKPMonitorFieldEnabled | kTKPMonitorFieldPrimary | kTKPMonitorFieldMirror;
        entry.capabilities = capabilities(output);
        entry.enabled = output->isEnabled();
        entry.primary = output->isPrimary();
        entry.mirrorSource = outputIdentifier(replicationSource(currentConfig, output));
        if (entry.enabled) {
            QRect bounds = output->geometry();
            entry.bounds = {{double(bounds.x()), double(bounds.y())},
                            {double(bounds.width()), double(bounds.height())}};
            entry.rotation = rotationValue(output->rotation());
            entry.scale = output->scale();
            entry.fields |= kTKPMonitorFieldBounds | kTKPMonitorFieldScale | kTKPMonitorFieldRotation;
            if (auto mode = output->currentMode()) {
                entry.pixelWidth = uint32_t(mode->size().width());
                entry.pixelHeight = uint32_t(mode->size().height());
                entry.refreshRate = mode->refreshRate();
                entry.fields |= kTKPMonitorFieldPixels | kTKPMonitorFieldRefresh;
            }
        }
        const auto modes = output->modes();
        entry.modeCount = size_t(modes.size());
        auto *modeEntries = static_cast<TKPMonitorMode *>(calloc(entry.modeCount, sizeof(TKPMonitorMode)));
        entry.modes = modeEntries;
        if (entry.modeCount && !modeEntries) {
            destroy(snapshot);
            return kTKPStatusNoMemory;
        }
        size_t modeIndex = 0;
        for (const auto &mode : modes) {
            TKPMonitorMode &native = modeEntries[modeIndex++];
            native.size = sizeof native;
            native.identifier = record.modes.at(mode->id());
            native.width = uint32_t(mode->size().width());
            native.height = uint32_t(mode->size().height());
            native.refreshRate = mode->refreshRate();
            native.preferred = output->preferredModes().contains(mode->id());
            if (entry.enabled && mode->id() == output->currentModeId())
                entry.currentMode = native.identifier;
        }
        snapshot->capabilities |= entry.capabilities;
    }
    *out = snapshot;
    return kTKPStatusSuccess;
}

bool integralPosition(double value) {
    return std::isfinite(value) && value >= std::numeric_limits<int>::min() &&
           value <= std::numeric_limits<int>::max() && std::floor(value) == value;
}

TKPMonitorResult configure(const TKPMonitorRequest *request, uint64_t *transaction) {
    if (!request || !transaction)
        return kTKPMonitorResultInvalid;
    *transaction = 0;
    if (!refresh())
        return kTKPMonitorResultUnavailable;
    if (request->revision != revision)
        return kTKPMonitorResultStale;
    if (request->operation != kTKPMonitorOperationValidate && request->operation != kTKPMonitorOperationPersistent)
        return kTKPMonitorResultUnsupported;
    if (!currentConfig->supportedFeatures().testFlag(Config::Feature::Writable))
        return kTKPMonitorResultDenied;

    ConfigPtr desired = currentConfig->clone();
    OutputPtr primary;
    std::vector<int> excludedPrimary;
    for (size_t i = 0; i < request->configurationCount; ++i) {
        const auto &change = request->configurations[i];
        const MonitorRecord *record = findRecord(change.monitor);
        if (!record)
            return kTKPMonitorResultStale;
        OutputPtr output = desired->output(record->output);
        if (!output)
            return kTKPMonitorResultStale;
        if (change.changes & ~capabilities(output))
            return kTKPMonitorResultUnsupported;
        if (change.changes & kTKPMonitorCapabilityConfigureMode) {
            auto mode = std::find_if(record->modes.begin(), record->modes.end(),
                                     [&](const auto &value) { return value.second == change.mode; });
            if (mode == record->modes.end())
                return kTKPMonitorResultStale;
            output->setCurrentModeId(mode->first);
            output->setExplicitLogicalSize(desired->logicalSizeForOutput(*output));
        }
        if (change.changes & kTKPMonitorCapabilityConfigurePosition) {
            if (!integralPosition(change.position.x) || !integralPosition(change.position.y))
                return kTKPMonitorResultInvalid;
            output->setPos(QPoint(int(change.position.x), int(change.position.y)));
        }
        if (change.changes & kTKPMonitorCapabilityConfigureScale) {
            if (!std::isfinite(change.scale) || change.scale <= 0)
                return kTKPMonitorResultInvalid;
            output->setScale(change.scale);
            output->setExplicitLogicalSize(desired->logicalSizeForOutput(*output));
        }
        if (change.changes & kTKPMonitorCapabilityConfigureRotation) {
            if (change.rotation > kTKPMonitorRotationFlipped270)
                return kTKPMonitorResultInvalid;
            output->setRotation(nativeRotation(change.rotation));
            output->setExplicitLogicalSize(desired->logicalSizeForOutput(*output));
        }
        if (change.changes & kTKPMonitorCapabilityConfigureEnabled)
            output->setEnabled(change.enabled);
        if (change.changes & kTKPMonitorCapabilityConfigurePrimary) {
            if (change.primary) {
                if (primary)
                    return kTKPMonitorResultInvalid;
                primary = output;
            } else {
                excludedPrimary.push_back(output->id());
            }
        }
    }
    // Apply mirror changes after all mode, scale and position changes have
    // been assembled so the destination shares the source's final desktop.
    for (size_t i = 0; i < request->configurationCount; ++i) {
        const auto &change = request->configurations[i];
        if (!(change.changes & kTKPMonitorCapabilityConfigureMirror))
            continue;
        const auto output = desired->output(findRecord(change.monitor)->output);
        if (!change.mirrorSource) {
            output->setReplicationSource(0);
            if (!(change.changes & kTKPMonitorCapabilityConfigurePosition)) {
                int right = 0;
                for (const auto &other : desired->connectedOutputs())
                    if (other != output && other->isEnabled())
                        right = std::max(right, other->geometry().right() + 1);
                output->setPos(QPoint(right, 0));
            }
            continue;
        }
        const MonitorRecord *record = findRecord(change.mirrorSource);
        if (!record)
            return kTKPMonitorResultStale;
        const auto source = desired->output(record->output);
        if (!source || source == output || !source->isEnabled() || !output->isEnabled())
            return kTKPMonitorResultInvalid;
        const auto sourceMode = source->currentMode();
        const auto destinationMode = output->currentMode();
        if (!sourceMode || !destinationMode)
            return kTKPMonitorResultInvalid;
        const QSize sourceSize = source->geometry().size();
        QSize destinationPixels = destinationMode->size();
        if (!output->isHorizontal())
            destinationPixels.transpose();
        if (sourceSize.isEmpty() || destinationPixels.isEmpty())
            return kTKPMonitorResultInvalid;
        // Match the source's logical desktop where the aspect ratios agree.
        // Otherwise scale and center the destination to share its native
        // viewport without introducing a second independent desktop region.
        const double minimumScale = std::max(double(destinationPixels.width()) / sourceSize.width(),
                                             double(destinationPixels.height()) / sourceSize.height());
        const double scale = std::ceil(minimumScale * 120) / 120;
        if ((change.changes & kTKPMonitorCapabilityConfigureScale) && std::abs(change.scale - scale) > 1.0 / 120)
            return kTKPMonitorResultInvalid;
        output->setScale(scale);
        output->setExplicitLogicalSize(desired->logicalSizeForOutput(*output));
        const QSize logical = output->geometry().size();
        const QPoint position = source->pos() + QPoint((sourceSize.width() - logical.width()) / 2,
                                                       (sourceSize.height() - logical.height()) / 2);
        if ((change.changes & kTKPMonitorCapabilityConfigurePosition) && output->pos() != position)
            return kTKPMonitorResultInvalid;
        output->setPos(position);
        output->setReplicationSource(source->id());
        if (!replicationGeometry(source->geometry(), output->geometry()))
            return kTKPMonitorResultUnsupported;
    }
    if (primary && !primary->isEnabled())
        return kTKPMonitorResultInvalid;
    if (!primary)
        primary = desired->primaryOutput();
    if (primary && std::find(excludedPrimary.begin(), excludedPrimary.end(), primary->id()) != excludedPrimary.end())
        primary.reset();
    const auto outputs = desired->connectedOutputs();
    if (!primary || !primary->isEnabled()) {
        for (const auto &output : outputs)
            if (output->isEnabled() &&
                std::find(excludedPrimary.begin(), excludedPrimary.end(), output->id()) == excludedPrimary.end()) {
                primary = output;
                break;
            }
    }
    if (!primary || !primary->isEnabled())
        return kTKPMonitorResultInvalid;
    if (desired->supportedFeatures().testFlag(Config::Feature::PrimaryDisplay))
        desired->setPrimaryOutput(primary);
    QRect bounds;
    for (const auto &output : outputs)
        if (output->isEnabled() && output->isPositionable())
            bounds = bounds.united(output->geometry());
    if (!bounds.isValid() || !desired->screen())
        return kTKPMonitorResultInvalid;
    desired->screen()->setCurrentSize(bounds.size());
    if (!Config::canBeApplied(desired))
        return kTKPMonitorResultInvalid;
    if (request->operation == kTKPMonitorOperationValidate)
        return kTKPMonitorResultSuccess;

    // Recheck service ownership and native state immediately before the
    // one-shot persistent request. The compositor has the final say.
    const auto expected = revision;
    if (!refresh())
        return kTKPMonitorResultUnavailable;
    if (revision != expected)
        return kTKPMonitorResultStale;
    const bool accepted = execute(new KScreen::SetConfigOperation(desired)).accepted;
    if (!refresh())
        return kTKPMonitorResultUnavailable;
    if (!accepted)
        return kTKPMonitorResultFailed;
    for (const auto &target : desired->connectedOutputs()) {
        const auto actual = currentConfig->output(target->id());
        if (!actual || outputKey(actual) != outputKey(target) || actual->isEnabled() != target->isEnabled())
            return kTKPMonitorResultFailed;
        if (target->isEnabled() &&
            (actual->currentModeId() != target->currentModeId() || actual->pos() != target->pos() ||
             std::abs(actual->scale() - target->scale()) > 1.0 / 120 || actual->rotation() != target->rotation() ||
             actual->isPrimary() != target->isPrimary()))
            return kTKPMonitorResultFailed;
        if (target->replicationSource()) {
            const auto source = currentConfig->output(target->replicationSource());
            if (!source || !replicationGeometry(source->geometry(), actual->geometry()))
                return kTKPMonitorResultFailed;
        }
    }
    return kTKPMonitorResultSuccess;
}

void shutdown() {
    currentConfig.reset();
    records.clear();
    currentOwner.clear();
    currentSignature.clear();
    revision = 0;
    ownedApplication.reset();
}

} // namespace

extern "C" void TKPKScreenInstall(void) {
    const TKPBackendMonitorProvider provider = {read, destroy, configure, shutdown};
    TKPBackendSetMonitorProvider(&provider);
}
#else
extern "C" void TKPKScreenInstall(void) {}
#endif
