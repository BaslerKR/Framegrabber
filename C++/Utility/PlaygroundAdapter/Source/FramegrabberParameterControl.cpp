#include "FramegrabberSourceController.h"

#include <QDebug>
#include <QDomDocument>
#include <QHash>
#include <QSet>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <set>
#include <tuple>
#include <type_traits>
#include <utility>

// Applet parameters are exposed per DMA channel under the scope "Applet:<dma>". Their
// names are the SDK access names (Fg_getParameterNameById). CoaXPress camera features are
// exposed per DMA channel under "Camera:<transport>:<dma>"; their names are GenICam feature
// names parsed from the SDK's feature XML. Neither scope has GenICam selectors, so targets
// carry an empty selector list. Both scopes provide a category path, visibility, preferred
// representation and numeric constraints so a consumer can render the tree.

namespace
{
using Error = DeviceParameterError;
using Kind = DeviceParameterKind;
using FeatureKind = Framegrabber::AppletFeatureKind;
using Transport = Framegrabber::CameraTransport;

constexpr const char* kAppletPrefix = "Applet:";
constexpr const char* kCameraPrefix = "Camera:";

std::string appletScope(const unsigned int dmaIndex)
{
    return kAppletPrefix + std::to_string(dmaIndex);
}

std::optional<unsigned int> parseAppletScope(const std::string& scope)
{
    const std::string prefix(kAppletPrefix);
    if (scope.compare(0, prefix.size(), prefix) != 0 || scope.size() == prefix.size())
    {
        return std::nullopt;
    }
    unsigned int dmaIndex = 0;
    const char* first = scope.data() + prefix.size();
    const char* last = scope.data() + scope.size();
    const auto parsed = std::from_chars(first, last, dmaIndex);
    if (parsed.ec != std::errc{} || parsed.ptr != last || scope != appletScope(dmaIndex))
    {
        return std::nullopt;
    }
    return dmaIndex;
}

std::string transportLabel(const Transport transport)
{
    switch (transport)
    {
    case Transport::CoaXPress: return "cxp";
    case Transport::CameraLink: return "cl";
    case Transport::None: break;
    }
    return "none";
}

std::string cameraScope(const Transport transport, const unsigned int dmaIndex)
{
    return std::string(kCameraPrefix) + transportLabel(transport) + ":" + std::to_string(dmaIndex);
}

struct CameraScope
{
    Transport transport = Transport::None;
    unsigned int dmaIndex = 0;
};

std::optional<CameraScope> parseCameraScope(const std::string& scope)
{
    const std::string prefix(kCameraPrefix);
    if (scope.compare(0, prefix.size(), prefix) != 0 || scope.size() == prefix.size())
    {
        return std::nullopt;
    }
    const std::string rest = scope.substr(prefix.size());
    const auto separator = rest.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 == rest.size())
    {
        return std::nullopt;
    }
    const std::string label = rest.substr(0, separator);
    Transport transport = Transport::None;
    if (label == "cxp") transport = Transport::CoaXPress;
    else if (label == "cl") transport = Transport::CameraLink;
    else return std::nullopt;
    unsigned int dmaIndex = 0;
    const char* first = rest.data() + separator + 1;
    const char* last = rest.data() + rest.size();
    const auto parsed = std::from_chars(first, last, dmaIndex);
    if (parsed.ec != std::errc{} || parsed.ptr != last
        || scope != cameraScope(transport, dmaIndex))
    {
        return std::nullopt;
    }
    return CameraScope{transport, dmaIndex};
}

DeviceParameterResult failure(const Error error, std::string message)
{
    DeviceParameterResult result;
    result.error = error;
    result.message = std::move(message);
    return result;
}

std::optional<Kind> parameterKind(const FeatureKind kind)
{
    switch (kind)
    {
    case FeatureKind::Integer: return Kind::Integer;
    case FeatureKind::Float: return Kind::Float;
    case FeatureKind::Boolean: return Kind::Boolean;
    case FeatureKind::String: return Kind::String;
    case FeatureKind::Enumeration: return Kind::Enumeration;
    case FeatureKind::Command: return Kind::Command;
    default: return std::nullopt;
    }
}

std::optional<Kind> cameraKind(const QString& tag)
{
    if (tag == QStringLiteral("Integer") || tag == QStringLiteral("IntReg")
        || tag == QStringLiteral("MaskedIntReg"))
        return Kind::Integer;
    if (tag == QStringLiteral("Float") || tag == QStringLiteral("FloatReg")) return Kind::Float;
    if (tag == QStringLiteral("Boolean")) return Kind::Boolean;
    if (tag == QStringLiteral("String") || tag == QStringLiteral("StringReg")) return Kind::String;
    if (tag == QStringLiteral("Enumeration")) return Kind::Enumeration;
    if (tag == QStringLiteral("Command")) return Kind::Command;
    return std::nullopt;
}

DeviceParameterRepresentation representationFor(const Kind kind)
{
    switch (kind)
    {
    case Kind::Integer:
    case Kind::Float: return DeviceParameterRepresentation::Number;
    case Kind::Boolean: return DeviceParameterRepresentation::Toggle;
    case Kind::Enumeration: return DeviceParameterRepresentation::Choice;
    case Kind::String: return DeviceParameterRepresentation::Text;
    case Kind::Command: return DeviceParameterRepresentation::Automatic;
    }
    return DeviceParameterRepresentation::Automatic;
}

DeviceParameterVisibility visibilityFrom(const QString& visibility)
{
    if (visibility == QStringLiteral("Expert")) return DeviceParameterVisibility::Advanced;
    if (visibility == QStringLiteral("Guru")) return DeviceParameterVisibility::Expert;
    if (visibility == QStringLiteral("Invisible")) return DeviceParameterVisibility::Hidden;
    return DeviceParameterVisibility::Primary;
}

std::string accessName(const Framegrabber::AppletFeatureNode& node)
{
    return node.accessName.empty() ? node.name : node.accessName;
}

/** @brief Converts an SDK integer to the exact signed protocol integer, if representable. */
std::optional<std::int64_t> signedInteger(const Framegrabber::ParameterValue& value)
{
    return std::visit([](const auto& typed) -> std::optional<std::int64_t> {
        using T = std::decay_t<decltype(typed)>;
        if constexpr (std::is_same_v<T, std::uint64_t>)
        {
            if (typed > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                return std::nullopt;
            return static_cast<std::int64_t>(typed);
        }
        else if constexpr (std::is_integral_v<T>)
        {
            return static_cast<std::int64_t>(typed);
        }
        else
        {
            return std::nullopt;
        }
    }, value);
}

std::optional<double> floatingValue(const Framegrabber::ParameterValue& value)
{
    if (const auto* number = std::get_if<double>(&value))
    {
        return *number;
    }
    return std::nullopt;
}

/** @brief Project numeric limits reported for an available applet or camera feature. */
void applyNumericLimits(DeviceParameterDescriptor& result, const Framegrabber::AppletParameterLimits& limits)
{
    if (result.kind == Kind::Integer)
    {
        const auto minimum = limits.minimum ? signedInteger(*limits.minimum) : std::nullopt;
        const auto maximum = limits.maximum ? signedInteger(*limits.maximum) : std::nullopt;
        const auto increment = limits.increment ? signedInteger(*limits.increment) : std::nullopt;
        // Reported limits are used only when they are mutually consistent.
        if (!(minimum && maximum && *minimum > *maximum))
        {
            result.integerMinimum = minimum;
            result.integerMaximum = maximum;
            if (minimum && increment && *increment > 1) result.integerIncrement = increment;
        }
    }
    else
    {
        const auto minimum = limits.minimum ? floatingValue(*limits.minimum) : std::nullopt;
        const auto maximum = limits.maximum ? floatingValue(*limits.maximum) : std::nullopt;
        const auto increment = limits.increment ? floatingValue(*limits.increment) : std::nullopt;
        if (minimum && std::isfinite(*minimum)) result.floatMinimum = minimum;
        if (maximum && std::isfinite(*maximum)) result.floatMaximum = maximum;
        if (result.floatMinimum && result.floatMaximum && *result.floatMinimum > *result.floatMaximum)
        {
            result.floatMinimum.reset();
            result.floatMaximum.reset();
        }
        if (increment && std::isfinite(*increment) && *increment > 0) result.floatIncrement = increment;
    }
}

bool parameterPrototypeMatches(const Framegrabber::ParameterValue& prototype, const Kind kind) noexcept
{
    switch (kind)
    {
    case Kind::Integer:
    case Kind::Boolean:
    case Kind::Enumeration:
        return std::visit([](const auto& value) {
            return std::is_integral_v<std::decay_t<decltype(value)>>;
        }, prototype);
    case Kind::Float: return std::holds_alternative<double>(prototype);
    case Kind::String: return std::holds_alternative<std::string>(prototype);
    case Kind::Command: return true;
    }
    return false;
}

/** @brief Stores an exact integer in the SDK type of the prototype, refusing overflow. */
bool assignInteger(Framegrabber::ParameterValue& prototype, const std::int64_t value)
{
    return std::visit([value](auto& typed) -> bool {
        using T = std::decay_t<decltype(typed)>;
        if constexpr (std::is_integral_v<T>)
        {
            if constexpr (std::is_signed_v<T>)
            {
                if (value < static_cast<std::int64_t>((std::numeric_limits<T>::min)())
                    || value > static_cast<std::int64_t>((std::numeric_limits<T>::max)()))
                    return false;
            }
            else
            {
                if (value < 0
                    || static_cast<std::uint64_t>(value)
                        > static_cast<std::uint64_t>((std::numeric_limits<T>::max)()))
                    return false;
            }
            typed = static_cast<T>(value);
            return true;
        }
        else
        {
            return false;
        }
    }, prototype);
}

const Framegrabber::AppletFeatureNode* findNode(
    const std::vector<Framegrabber::AppletFeatureNode>& nodes,
    const std::string& name,
    std::vector<std::string>* categoryPath = nullptr)
{
    for (const auto& node : nodes)
    {
        if (node.kind == FeatureKind::Category)
        {
            if (categoryPath)
            {
                const std::string segment = node.displayName.empty() ? node.name : node.displayName;
                if (categoryPath->size() < deviceParameterCategoryDepthLimit
                    && !segment.empty() && segment.size() <= deviceParameterCategorySegmentLimit)
                {
                    categoryPath->push_back(segment);
                    if (const auto* found = findNode(node.children, name, categoryPath)) return found;
                    categoryPath->pop_back();
                }
                continue;
            }
            if (const auto* found = findNode(node.children, name)) return found;
        }
        else if (accessName(node) == name)
        {
            return &node;
        }
    }
    return nullptr;
}

bool sameObservation(const DeviceParameterDescriptor& a, const DeviceParameterDescriptor& b)
{
    const auto fields = [](const DeviceParameterDescriptor& d) {
        return std::tie(d.kind, d.displayName, d.description, d.unit, d.available, d.readable,
            d.writable, d.unavailableReason, d.observationError, d.value, d.integerMinimum,
            d.integerMaximum, d.integerIncrement, d.floatMinimum, d.floatMaximum,
            d.floatIncrement, d.enumEntries, d.target.selectors, d.categoryPath, d.visibility,
            d.representation, d.producerShared);
    };
    return fields(a) == fields(b);
}

template<class Callback, class Value>
void complete(const Callback& callback, Value value) noexcept
{
    try { callback(std::move(value)); }
    catch (...) { qWarning() << "[Framegrabber] parameter consumer callback threw."; }
}

QString elementText(const QDomElement& element, const QString& childName)
{
    return element.firstChildElement(childName).text().trimmed();
}

QString featureDisplayName(const QDomElement& element, const QString& fallback)
{
    const QString displayName = elementText(element, QStringLiteral("DisplayName"));
    return displayName.isEmpty() ? fallback : displayName;
}

/** @brief One feature and category index built once per XML document. */
struct CameraDocumentIndex
{
    QHash<QString, QDomElement> features;
    QHash<QString, QDomElement> categories;
};

void indexCameraElement(const QDomElement& element, CameraDocumentIndex* index)
{
    const QString name = element.attribute(QStringLiteral("Name"));
    if (!name.isEmpty())
    {
        if (element.tagName() == QStringLiteral("Category")) index->categories.insert(name, element);
        else if (cameraKind(element.tagName())) index->features.insert(name, element);
    }
    for (QDomElement child = element.firstChildElement(); !child.isNull();
         child = child.nextSiblingElement())
        indexCameraElement(child, index);
}

CameraDocumentIndex indexCameraDocument(const QDomElement& root)
{
    CameraDocumentIndex index;
    indexCameraElement(root, &index);
    return index;
}

/** @brief Resolves the access mode declared on the feature or the register it references. */
QString featureAccessMode(const QDomElement& feature, const CameraDocumentIndex& index)
{
    const QString imposed = elementText(feature, QStringLiteral("ImposedAccessMode")).trimmed();
    if (!imposed.isEmpty()) return imposed;
    const QString direct = elementText(feature, QStringLiteral("AccessMode")).trimmed();
    if (!direct.isEmpty()) return direct;
    const QString value = elementText(feature, QStringLiteral("pValue")).trimmed();
    const QString command = elementText(feature, QStringLiteral("pCommand")).trimmed();
    const QDomElement referenced = index.features.value(
        value.isEmpty() ? command : value);
    return referenced.isNull() ? QString()
                               : elementText(referenced, QStringLiteral("AccessMode")).trimmed();
}

void appendCategoryPath(std::vector<std::string>* path, const QString& displayName,
                        const QString& fallback)
{
    const std::string segment = (displayName.isEmpty() ? fallback : displayName).toStdString();
    if (segment.empty() || segment.size() > deviceParameterCategorySegmentLimit) return;
    if (path->size() >= deviceParameterCategoryDepthLimit) return;
    path->push_back(segment);
}

void collectCategory(const CameraDocumentIndex& index, const QDomElement& category,
                     std::vector<std::string> path,
                     std::vector<FramegrabberCameraFeatureDeclaration>* features,
                     QSet<QString>& visiting)
{
    const QString categoryName = category.attribute(QStringLiteral("Name"));
    if (categoryName.isEmpty() || visiting.contains(categoryName)) return;
    visiting.insert(categoryName);
    if (categoryName != QStringLiteral("Root"))
        appendCategoryPath(&path, featureDisplayName(category, categoryName), categoryName);

    for (QDomElement child = category.firstChildElement(QStringLiteral("pFeature"));
         !child.isNull();
         child = child.nextSiblingElement(QStringLiteral("pFeature")))
    {
        const QString featureName = child.text().trimmed();
        const QDomElement childCategory = index.categories.value(featureName);
        if (!childCategory.isNull())
        {
            collectCategory(index, childCategory, path, features, visiting);
            continue;
        }
        const QDomElement feature = index.features.value(featureName);
        if (feature.isNull()) continue;
        if (!cameraKind(feature.tagName())) continue;
        if (path.size() > deviceParameterCategoryDepthLimit) continue;
        FramegrabberCameraFeatureDeclaration declaration;
        declaration.name = featureName.toStdString();
        declaration.tag = feature.tagName().toStdString();
        declaration.displayName = featureDisplayName(feature, featureName).toStdString();
        declaration.description = elementText(feature, QStringLiteral("Description")).toStdString();
        if (declaration.description.empty())
            declaration.description = elementText(feature, QStringLiteral("ToolTip")).toStdString();
        declaration.unit = elementText(feature, QStringLiteral("Unit")).toStdString();
        declaration.accessMode = featureAccessMode(feature, index).toStdString();
        declaration.visibility = visibilityFrom(elementText(feature, QStringLiteral("Visibility")));
        declaration.lockedFeature = elementText(feature, QStringLiteral("pIsLocked")).toStdString();
        declaration.availableFeature = elementText(feature, QStringLiteral("pIsAvailable")).toStdString();
        declaration.categoryPath = path;
        const QDomNodeList entries = feature.elementsByTagName(QStringLiteral("EnumEntry"));
        for (int position = 0; position < entries.count(); ++position)
        {
            const QString entry = entries.at(position).toElement().attribute(QStringLiteral("Name"));
            if (!entry.isEmpty()) declaration.enumEntries.push_back(entry.toStdString());
        }
        features->push_back(std::move(declaration));
    }
    visiting.remove(categoryName);
}

std::vector<FramegrabberCameraFeatureDeclaration> parseCameraFeatureDeclarations(
    const std::string& xml)
{
    std::vector<FramegrabberCameraFeatureDeclaration> features;
    if (xml.empty()) return features;
    QDomDocument document;
    if (!document.setContent(QString::fromStdString(xml)))
    {
        qWarning() << "[Framegrabber] Camera feature XML could not be parsed.";
        return features;
    }
    const QDomElement root = document.documentElement();
    const CameraDocumentIndex index = indexCameraDocument(root);
    QSet<QString> visiting;
    const QDomElement rootCategory = index.categories.value(QStringLiteral("Root"));
    if (!rootCategory.isNull())
    {
        collectCategory(index, rootCategory, {}, &features, visiting);
    }
    else
    {
        const QDomNodeList categories = root.elementsByTagName(QStringLiteral("Category"));
        for (int position = 0; position < categories.count(); ++position)
        {
            const QDomElement category = categories.at(position).toElement();
            const QDomElement parent = category.parentNode().toElement();
            if (parent.isNull() || parent.tagName() != QStringLiteral("Categories")) continue;
            collectCategory(index, category, {}, &features, visiting);
        }
    }
    return features;
}

const FramegrabberCameraFeatureDeclaration* findCameraFeature(
    const std::vector<FramegrabberCameraFeatureDeclaration>& features, const std::string& name)
{
    for (const auto& feature : features)
        if (feature.name == name) return &feature;
    return nullptr;
}
}

DeviceParameterDescriptor FramegrabberSourceController::observeParameter(
    const Framegrabber::AppletFeatureNode& node,
    const unsigned int dmaIndex,
    const std::string& connection,
    const std::vector<std::string>& categoryPath)
{
    DeviceParameterDescriptor result;
    result.target = {connection, appletScope(dmaIndex), accessName(node), {}};
    result.kind = parameterKind(node.kind).value_or(Kind::String);
    result.displayName = node.displayName;
    result.description = node.description.empty() ? node.toolTip : node.description;
    result.categoryPath = categoryPath;
    result.representation = representationFor(result.kind);
    result.available = node.parameterId >= 0 && (node.readable || node.writable);
    result.readable = result.available && node.readable && result.kind != Kind::Command;
    result.writable = result.available && node.writable;
    if (!result.available)
    {
        result.unavailableReason = node.parameterId < 0
            ? "The applet description does not bind this feature to a parameter."
            : "The parameter is not accessible in the current applet state.";
    }
    if (result.kind == Kind::Enumeration)
    {
        for (const auto& entry : node.enumEntries) result.enumEntries.push_back(entry.name);
    }

    const auto addError = [&result](const std::string& message) {
        if (!result.observationError.empty()) result.observationError += "; ";
        result.observationError += message;
    };
    if (result.available && (result.kind == Kind::Integer || result.kind == Kind::Float)
        && _backend.appletParameterLimits)
    {
        const auto limits = _backend.appletParameterLimits(node.parameterId, dmaIndex);
        applyNumericLimits(result, limits);
    }

    if (result.readable && _backend.getAppletParameter)
    {
        Framegrabber::ParameterValue value = std::int64_t{0};
        if (!_backend.getAppletParameter(node.parameterId, dmaIndex, value, true))
        {
            addError("The SDK could not read the parameter.");
        }
        else
        {
            switch (result.kind)
            {
            case Kind::Integer:
                if (const auto number = signedInteger(value)) result.value = *number;
                else addError("The value is not representable as a signed 64-bit integer.");
                break;
            case Kind::Boolean:
                if (const auto number = signedInteger(value)) result.value = *number != 0;
                else addError("The boolean parameter has a non-integer SDK type.");
                break;
            case Kind::Float:
                if (const auto number = floatingValue(value); number && std::isfinite(*number))
                    result.value = *number;
                else if (const auto integral = signedInteger(value))
                    result.value = static_cast<double>(*integral);
                else addError("Non-finite numeric observation.");
                break;
            case Kind::String:
                if (const auto* textValue = std::get_if<std::string>(&value)) result.value = *textValue;
                else addError("The string parameter has a non-string SDK type.");
                break;
            case Kind::Enumeration:
            {
                const auto number = signedInteger(value);
                for (const auto& entry : node.enumEntries)
                    if (number && entry.value == *number) result.value = entry.name;
                if (!result.value) addError("The current value is not a declared enumeration entry.");
                break;
            }
            case Kind::Command:
                break;
            }
        }
    }

    const std::string key = connection + "/" + result.target.scope + "/" + result.target.name;
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    const std::string scopeKey = connection + "/" + result.target.scope;
    const bool scopeKnown = _scopeOrderBaselines.count(scopeKey) != 0;
    const auto previous = _observations.find(key);
    const bool changed = previous == _observations.end()
        || !sameObservation(previous->second, result);
    if (changed)
    {
        result.revision = ++_revision;
        if (previous != _observations.end() || scopeKnown)
            (void)bumpInventoryRevisionLocked(connection);
    }
    else
    {
        result.revision = previous->second.revision;
    }
    std::uint64_t inventoryRevision = 0;
    (void)ensureInventoryRevisionLocked(connection, &inventoryRevision);
    _observations[key] = result;
    return result;
}

DeviceParameterDescriptor FramegrabberSourceController::observeCameraParameter(
    const FramegrabberCameraFeatureDeclaration& declaration,
    const Transport transport, const unsigned int dmaIndex, const std::string& connection,
    std::string* gateError)
{
    if (gateError) gateError->clear();
    DeviceParameterDescriptor result;
    result.target = {connection, cameraScope(transport, dmaIndex), declaration.name, {}};
    result.kind = cameraKind(QString::fromStdString(declaration.tag)).value_or(Kind::String);
    result.displayName = declaration.displayName;
    result.description = declaration.description;
    result.unit = declaration.unit;
    result.categoryPath = declaration.categoryPath;
    result.visibility = declaration.visibility;
    result.representation = representationFor(result.kind);
    const QString mode = QString::fromStdString(declaration.accessMode).trimmed();
    const bool readable = mode.isEmpty() || mode == QStringLiteral("RW") || mode == QStringLiteral("RO");
    bool writable = (mode.isEmpty() || mode == QStringLiteral("RW") || mode == QStringLiteral("WO"))
        && !(_backend.isGrabbing && _backend.isGrabbing());
    // Dynamic GenICam gates are read from the device, so a locked or unavailable feature is
    // never reported writable from the static access mode alone.
    const auto readGate = [this, transport, dmaIndex](const std::string& feature, bool* value) {
        if (feature.empty() || !_backend.getCameraFeature) return false;
        Framegrabber::ParameterValue current = std::uint32_t{0};
        if (!_backend.getCameraFeature(transport, dmaIndex, feature, current)) return false;
        const auto boolean = signedInteger(current);
        if (!boolean) return false;
        *value = *boolean != 0;
        return true;
    };
    const auto addObservationError = [&result](const std::string& message) {
        if (!result.observationError.empty()) result.observationError += "; ";
        result.observationError += message;
    };
    bool locked = false;
    if (!declaration.lockedFeature.empty())
    {
        if (!readGate(declaration.lockedFeature, &locked))
        {
            writable = false;
            if (gateError) *gateError = "The camera lock state could not be read.";
        }
        else if (locked)
        {
            writable = false;
        }
    }
    bool available = true;
    if (!declaration.availableFeature.empty())
    {
        if (!readGate(declaration.availableFeature, &available))
        {
            writable = false;
            if (gateError) *gateError = "The camera availability state could not be read.";
        }
        else if (!available)
        {
            writable = false;
        }
    }
    result.readable = readable && result.kind != Kind::Command;
    result.writable = writable;
    result.available = available && (result.readable || result.writable);
    if (!result.available)
        result.unavailableReason = available
            ? "The camera does not allow this feature in its current access mode."
            : "The device reports this feature as unavailable.";
    if (result.kind == Kind::Enumeration) result.enumEntries = declaration.enumEntries;

    if (result.kind == Kind::Command)
    {
        result.value.reset();
    }
    else if (result.readable && _backend.getCameraFeature)
    {
        Framegrabber::ParameterValue value = std::int64_t{0};
        if (result.kind == Kind::Float) value = 0.0;
        else if (result.kind == Kind::String || result.kind == Kind::Enumeration) value = std::string{};
        else if (result.kind == Kind::Boolean) value = std::uint32_t{0};
        if (!_backend.getCameraFeature(transport, dmaIndex, declaration.name, value))
        {
            addObservationError("The SDK could not read the camera feature.");
        }
        else
        {
            switch (result.kind)
            {
            case Kind::Integer:
                if (const auto number = signedInteger(value)) result.value = *number;
                else result.observationError = "The value is not representable as a signed 64-bit integer.";
                break;
            case Kind::Boolean:
                if (const auto number = signedInteger(value)) result.value = *number != 0;
                else result.observationError = "The boolean feature has a non-integer SDK type.";
                break;
            case Kind::Float:
                if (const auto number = floatingValue(value); number && std::isfinite(*number))
                    result.value = *number;
                else if (const auto integral = signedInteger(value))
                    result.value = static_cast<double>(*integral);
                else result.observationError = "Non-finite numeric observation.";
                break;
            case Kind::String:
                if (const auto* textValue = std::get_if<std::string>(&value)) result.value = *textValue;
                else result.observationError = "The string feature has a non-string SDK type.";
                break;
            case Kind::Enumeration:
                if (const auto* entry = std::get_if<std::string>(&value)) result.value = *entry;
                else result.observationError = "The enumeration feature has a non-string SDK type.";
                break;
            case Kind::Command:
                break;
            }
        }
    }

    if (result.available && (result.kind == Kind::Integer || result.kind == Kind::Float)
        && _backend.cameraFeatureLimits)
    {
        const auto limits = _backend.cameraFeatureLimits(transport, dmaIndex, declaration.name,
            result.kind == Kind::Float);
        applyNumericLimits(result, limits);
    }

    const std::string key = connection + "/" + result.target.scope + "/" + result.target.name;
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    const std::string scopeKey = connection + "/" + result.target.scope;
    const bool scopeKnown = _scopeOrderBaselines.count(scopeKey) != 0;
    const auto previous = _observations.find(key);
    const bool changed = previous == _observations.end()
        || !sameObservation(previous->second, result);
    if (changed)
    {
        result.revision = ++_revision;
        if (previous != _observations.end() || scopeKnown)
            (void)bumpInventoryRevisionLocked(connection);
    }
    else
    {
        result.revision = previous->second.revision;
    }
    std::uint64_t inventoryRevision = 0;
    (void)ensureInventoryRevisionLocked(connection, &inventoryRevision);
    _observations[key] = result;
    return result;
}

FramegrabberSourceController::Observation FramegrabberSourceController::observeAll(
    const std::string& connection, const bool purge)
{
    Observation result;
    std::set<std::string> seen;
    const auto visit = [&](DeviceParameterDescriptor descriptor) {
        const std::string key = descriptor.target.connectionId + "/"
            + descriptor.target.scope + "/" + descriptor.target.name;
        seen.insert(key);
        if (result.descriptors.size() < deviceParameterSnapshotDescriptorLimit)
            result.descriptors.push_back(std::move(descriptor));
        else if (result.error.empty())
            result.error = "The parameter inventory exceeds the snapshot bound.";
    };

    const int dmaCount = _backend.dmaCount ? _backend.dmaCount() : 0;
    const std::vector<std::string> liveScopesList = liveScopeOrder();
    const std::set<std::string> liveScopes(liveScopesList.begin(), liveScopesList.end());
    for (int dma = 0; dma < dmaCount && result.error.empty(); ++dma)
    {
        const auto dmaIndex = static_cast<unsigned int>(dma);
        const auto model = _backend.appletFeatureModel ? _backend.appletFeatureModel(dmaIndex)
                                                       : std::vector<Framegrabber::AppletFeatureNode>{};
        std::vector<std::string> path;
        std::vector<std::string> scopeKeys;
        std::function<void(const std::vector<Framegrabber::AppletFeatureNode>&)> flatten =
            [&](const std::vector<Framegrabber::AppletFeatureNode>& nodes) {
                for (const auto& node : nodes)
                {
                    if (node.kind == FeatureKind::Category)
                    {
                        const std::string segment = node.displayName.empty() ? node.name : node.displayName;
                        if (path.size() < deviceParameterCategoryDepthLimit
                            && !segment.empty()
                            && segment.size() <= deviceParameterCategorySegmentLimit)
                        {
                            path.push_back(segment);
                            flatten(node.children);
                            path.pop_back();
                        }
                        continue;
                    }
                    if (!parameterKind(node.kind)) continue;
                    auto descriptor = observeParameter(node, dmaIndex, connection, path);
                    scopeKeys.push_back(descriptor.target.connectionId + "/"
                        + descriptor.target.scope + "/" + descriptor.target.name);
                    visit(std::move(descriptor));
                }
            };
        flatten(model);
        markScopeOrder(connection, appletScope(dmaIndex), std::move(scopeKeys));
    }

    if (result.error.empty() && _backend.cameraCapabilities && _backend.cachedCameras
        && _backend.cameraFeatureXml)
    {
        for (const auto& capability : _backend.cameraCapabilities())
        {
            if (!capability.canReadFeatures || capability.transport == Transport::None) continue;
            for (const auto& camera : _backend.cachedCameras(capability.transport))
            {
                if (!camera.connected) continue;
                const auto declarations = cameraDeclarations(capability.transport,
                    camera.dmaIndex, connection);
                std::vector<std::string> scopeKeys;
                if (declarations)
                {
                    for (const auto& declaration : *declarations)
                    {
                        auto descriptor = observeCameraParameter(declaration, capability.transport,
                            camera.dmaIndex, connection);
                        scopeKeys.push_back(descriptor.target.connectionId + "/"
                            + descriptor.target.scope + "/" + descriptor.target.name);
                        visit(std::move(descriptor));
                        if (!result.error.empty()) break;
                    }
                }
                markScopeOrder(connection,
                    cameraScope(capability.transport, camera.dmaIndex), std::move(scopeKeys));
                if (!result.error.empty()) break;
            }
            if (!result.error.empty()) break;
        }
    }
    pruneScopeBaselines(connection, liveScopes);
    markWildcardScopeOrder(connection, liveScopesList);

    if (purge)
    {
        std::lock_guard<std::mutex> lock(_observationMutex);
        retainLiveGenerationLocked(connection);
        bool purged = false;
        for (auto it = _observations.begin(); it != _observations.end();)
        {
            if (it->second.target.connectionId == connection && !seen.count(it->first))
            {
                it = _observations.erase(it);
                purged = true;
            }
            else
            {
                ++it;
            }
        }
        if (purged)
            (void)bumpInventoryRevisionLocked(connection);
    }
    return result;
}

std::shared_ptr<const FramegrabberSourceController::CameraDeclarations>
FramegrabberSourceController::cameraDeclarations(const Transport transport,
                                                 const unsigned int dmaIndex,
                                                 const std::string& connection)
{
    const std::string key = connection + "/" + cameraScope(transport, dmaIndex);
    auto xml = _backend.cameraFeatureXml
        ? _backend.cameraFeatureXml(transport, dmaIndex) : std::string{};
    {
        std::lock_guard<std::mutex> lock(_observationMutex);
        retainLiveGenerationLocked(connection);
        if (xml.empty())
        {
            // A refresh or camera reconnect may temporarily report no XML; do not serve a
            // previous camera's feature list under the same connection and DMA.
            if (_cameraDeclarations.erase(key) != 0)
                (void)bumpInventoryRevisionLocked(connection);
            return {};
        }
        const auto cached = _cameraDeclarations.find(key);
        if (cached != _cameraDeclarations.end() && cached->second.xml == xml)
            return cached->second.declarations;
    }
    auto parsed = std::make_shared<const CameraDeclarations>(parseCameraFeatureDeclarations(xml));
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    const auto existing = _cameraDeclarations.find(key);
    const bool replaced = existing != _cameraDeclarations.end() && existing->second.xml != xml;
    _cameraDeclarations.insert_or_assign(key, CameraDeclarationCacheEntry{std::move(xml), parsed});
    if (replaced)
        (void)bumpInventoryRevisionLocked(connection);
    return parsed;
}

void FramegrabberSourceController::retainLiveGenerationLocked(const std::string& liveConnection)
{
    if (_retainedGenerationConnectionId == liveConnection) return;
    const std::string prefix = liveConnection + "/";
    const auto eraseOtherConnections = [&liveConnection](auto& entries) {
        for (auto it = entries.begin(); it != entries.end();)
        {
            if (it->second.target.connectionId != liveConnection) it = entries.erase(it);
            else ++it;
        }
    };
    eraseOtherConnections(_observations);
    eraseOtherConnections(_publishedObservations);
    for (auto it = _connectionInventoryRevisions.begin();
         it != _connectionInventoryRevisions.end();)
    {
        if (it->first != liveConnection) it = _connectionInventoryRevisions.erase(it);
        else ++it;
    }
    for (auto it = _scopeOrderBaselines.begin(); it != _scopeOrderBaselines.end();)
    {
        if (it->first.compare(0, prefix.size(), prefix) != 0)
            it = _scopeOrderBaselines.erase(it);
        else ++it;
    }
    for (auto it = _wildcardScopeOrder.begin(); it != _wildcardScopeOrder.end();)
    {
        if (it->first != liveConnection) it = _wildcardScopeOrder.erase(it);
        else ++it;
    }
    for (auto it = _cameraDeclarations.begin(); it != _cameraDeclarations.end();)
    {
        if (it->first.compare(0, prefix.size(), prefix) != 0)
            it = _cameraDeclarations.erase(it);
        else ++it;
    }
    _retainedGenerationConnectionId = liveConnection;
}

bool FramegrabberSourceController::inventoryRevisionAvailableLocked()
{
    if (_inventoryRevisionExhausted) return false;
    if (_inventoryRevisionCounter == (std::numeric_limits<std::uint64_t>::max)())
    {
        _inventoryRevisionExhausted = true;
        return false;
    }
    return true;
}

bool FramegrabberSourceController::nextInventoryRevisionLocked(std::uint64_t* revision)
{
    if (!revision || !inventoryRevisionAvailableLocked()) return false;
    *revision = ++_inventoryRevisionCounter;
    return true;
}

bool FramegrabberSourceController::ensureInventoryRevisionLocked(
    const std::string& connection, std::uint64_t* revision)
{
    if (!revision) return false;
    *revision = 0;
    retainLiveGenerationLocked(connection);
    if (_inventoryRevisionExhausted) return false;
    const auto found = _connectionInventoryRevisions.find(connection);
    if (found != _connectionInventoryRevisions.end() && found->second != 0)
    {
        *revision = found->second;
        return true;
    }
    std::uint64_t next = 0;
    if (!nextInventoryRevisionLocked(&next)) return false;
    _connectionInventoryRevisions[connection] = next;
    *revision = next;
    return true;
}

bool FramegrabberSourceController::bumpInventoryRevisionLocked(const std::string& connection)
{
    if (connection.empty()) return true;
    retainLiveGenerationLocked(connection);
    if (!inventoryRevisionAvailableLocked()) return false;
    std::uint64_t next = 0;
    if (!nextInventoryRevisionLocked(&next)) return false;
    _connectionInventoryRevisions[connection] = next;
    return true;
}

void FramegrabberSourceController::bumpInventoryRevision(const std::string& connection)
{
    if (connection.empty()) return;
    std::lock_guard<std::mutex> lock(_observationMutex);
    (void)bumpInventoryRevisionLocked(connection);
}

void FramegrabberSourceController::markScopeOrder(const std::string& connection,
                                                  const std::string& scope,
                                                  std::vector<std::string> keys)
{
    if (connection.empty() || scope.empty()) return;
    const std::string scopeKey = connection + "/" + scope;
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    const auto found = _scopeOrderBaselines.find(scopeKey);
    if (found == _scopeOrderBaselines.end())
    {
        _scopeOrderBaselines.emplace(scopeKey, std::move(keys));
        return;
    }
    if (found->second != keys)
    {
        found->second = std::move(keys);
        (void)bumpInventoryRevisionLocked(connection);
    }
}

void FramegrabberSourceController::markWildcardScopeOrder(
    const std::string& connection, std::vector<std::string> scopes)
{
    if (connection.empty()) return;
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    for (auto it = _wildcardScopeOrder.begin(); it != _wildcardScopeOrder.end();)
    {
        if (it->first != connection) it = _wildcardScopeOrder.erase(it);
        else ++it;
    }
    const auto found = _wildcardScopeOrder.find(connection);
    if (found == _wildcardScopeOrder.end())
    {
        _wildcardScopeOrder.emplace(connection, std::move(scopes));
        return;
    }
    if (found->second != scopes)
    {
        found->second = std::move(scopes);
        (void)bumpInventoryRevisionLocked(connection);
    }
}

void FramegrabberSourceController::pruneScopeBaselines(
    const std::string& connection, const std::set<std::string>& liveScopes)
{
    if (connection.empty()) return;
    const std::string prefix = connection + "/";
    std::lock_guard<std::mutex> lock(_observationMutex);
    retainLiveGenerationLocked(connection);
    bool retired = false;
    for (auto it = _scopeOrderBaselines.begin(); it != _scopeOrderBaselines.end();)
    {
        const bool sameConnection = it->first.compare(0, prefix.size(), prefix) == 0;
        if (!sameConnection)
        {
            it = _scopeOrderBaselines.erase(it);
            continue;
        }
        const std::string scope = it->first.substr(prefix.size());
        if (!liveScopes.count(scope))
        {
            it = _scopeOrderBaselines.erase(it);
            retired = true;
            continue;
        }
        ++it;
    }
    for (auto it = _wildcardScopeOrder.begin(); it != _wildcardScopeOrder.end();)
    {
        if (it->first != connection) it = _wildcardScopeOrder.erase(it);
        else ++it;
    }
    if (retired)
        (void)bumpInventoryRevisionLocked(connection);
}

std::vector<std::string> FramegrabberSourceController::liveScopeOrder() const
{
    std::set<std::string> scopes;
    const int dmaCount = std::max(0, _backend.dmaCount ? _backend.dmaCount() : 0);
    for (int dma = 0; dma < dmaCount; ++dma)
        scopes.insert(appletScope(static_cast<unsigned int>(dma)));
    if (_backend.cameraCapabilities && _backend.cachedCameras)
    {
        for (const auto& capability : _backend.cameraCapabilities())
        {
            if (!capability.canReadFeatures || capability.transport == Transport::None)
                continue;
            for (const auto& camera : _backend.cachedCameras(capability.transport))
            {
                if (camera.connected)
                    scopes.insert(cameraScope(capability.transport, camera.dmaIndex));
            }
        }
    }
    const auto rank = [](const std::string& scope)
        -> std::tuple<int, std::string, unsigned int> {
        if (const auto applet = parseAppletScope(scope))
            return {0, std::string(), *applet};
        if (const auto camera = parseCameraScope(scope))
            return {1, transportLabel(camera->transport), camera->dmaIndex};
        return {2, scope, 0U};
    };
    std::vector<std::string> result(scopes.begin(), scopes.end());
    std::sort(result.begin(), result.end(), [&](const std::string& left,
                                                const std::string& right) {
        return rank(left) < rank(right);
    });
    return result;
}

void FramegrabberSourceController::invalidateLiveInventory()
{
    if (!_sessionAvailable.load(std::memory_order_acquire)) return;
    const bool opened = _backend.isOpened && _backend.isOpened();
    const std::string connection = opened ? connectionId().toStdString() : std::string{};
    std::lock_guard<std::mutex> lock(_observationMutex);
    // Retire every obsolete generation here, not only when a subscription observes the
    // change: scoped queries without a subscription must not retain their caches.
    retainLiveGenerationLocked(connection);
    if (!connection.empty()) (void)bumpInventoryRevisionLocked(connection);
}

void FramegrabberSourceController::publishObservation(
    const std::string& connection, const bool snapshot, const Observation& observed)
{
    if (!_notifications.active()) return;
    const auto keyOf = [](const DeviceParameterDescriptor& descriptor) {
        return descriptor.target.connectionId + "/" + descriptor.target.scope + "/"
            + descriptor.target.name;
    };
    std::vector<DeviceParameterDescriptor> changed;
    std::vector<DeviceParameterTarget> invalidated;
    {
        std::lock_guard<std::mutex> lock(_observationMutex);
        retainLiveGenerationLocked(connection);
        if (snapshot)
        {
            // A snapshot is the complete current inventory; it also resets the publication
            // baseline so a later delta is measured against what consumers actually received.
            _publishedObservations.clear();
            for (const auto& descriptor : observed.descriptors)
                _publishedObservations[keyOf(descriptor)] = descriptor;
        }
        else
        {
            std::set<std::string> currentKeys;
            for (const auto& descriptor : observed.descriptors)
            {
                const std::string key = keyOf(descriptor);
                currentKeys.insert(key);
                const auto published = _publishedObservations.find(key);
                if (published == _publishedObservations.end()
                    || !sameObservation(published->second, descriptor))
                    changed.push_back(descriptor);
            }
            for (auto it = _publishedObservations.begin(); it != _publishedObservations.end();)
            {
                if (it->second.target.connectionId != connection)
                {
                    it = _publishedObservations.erase(it);
                    continue;
                }
                if (!currentKeys.count(it->first))
                {
                    invalidated.push_back(it->second.target);
                    it = _publishedObservations.erase(it);
                    continue;
                }
                ++it;
            }
            for (const auto& descriptor : changed)
                _publishedObservations[keyOf(descriptor)] = descriptor;
        }
    }
    if (snapshot)
    {
        _notifications.publishSnapshot(connection);
        return;
    }
    if (!changed.empty() || !invalidated.empty())
        _notifications.publishDelta(connection, std::move(changed), std::move(invalidated));
}

DeviceParameterChange FramegrabberSourceController::snapshotChange(
    const std::string& connection, const std::string& subscriptionId) const
{
    DeviceParameterChange change;
    change.kind = DeviceParameterChangeKind::Snapshot;
    change.connectionId = connection;
    change.subscriptionId = subscriptionId;
    std::lock_guard<std::mutex> lock(_observationMutex);
    for (const auto& entry : _observations)
    {
        const auto& descriptor = entry.second;
        if (descriptor.target.connectionId != connection) continue;
        if (change.descriptors.size() >= deviceParameterSnapshotDescriptorLimit) break;
        change.descriptors.push_back(descriptor);
        change.revision = std::max(change.revision, descriptor.revision);
    }
    return change;
}

bool FramegrabberSourceController::hasObservations(const std::string& connection) const
{
    std::lock_guard<std::mutex> lock(_observationMutex);
    for (const auto& entry : _observations)
        if (entry.second.target.connectionId == connection) return true;
    return false;
}

DeviceParameterResult FramegrabberSourceController::requestParameters(InventoryCompletion completion)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!completion) return failure(Error::InvalidArgument, "A completion is required.");
    if (!_sessionAvailable.load(std::memory_order_acquire)
        || (_backend.isOpened && !_backend.isOpened()))
        return failure(Error::Disconnected, "No applet is loaded.");
    if (workerBusy() || (_backend.tryBeginControl && !_backend.tryBeginControl()))
        return failure(Error::Busy, "Another frame grabber control operation is active.");
    const std::string connection = connectionId().toStdString();
    _work = QtConcurrent::run([this, connection, completion = std::move(completion)] {
        DeviceParameterInventory inventory;
        try {
            const Observation observed = observeAll(connection, true);
            if (!observed.error.empty()) {
                inventory.result = failure(Error::BackendFailure, observed.error);
            } else if (connectionId().toStdString() != connection) {
                inventory.result = failure(Error::Conflict, "Connection generation changed during enumeration.");
            } else {
                inventory.parameters = observed.descriptors;
            }
        } catch (const std::exception& error) {
            inventory.parameters.clear();
            inventory.result = failure(Error::BackendFailure, error.what());
        } catch (...) {
            inventory.parameters.clear();
            inventory.result = failure(Error::BackendFailure, "Unexpected parameter inventory failure.");
        }
        if (_backend.endControl) _backend.endControl();
        complete(completion, std::move(inventory));
    });
    return {};
}

DeviceParameterResult FramegrabberSourceController::requestReadParameter(
    DeviceParameterTarget target, IDeviceParameterControl::Completion completion)
{
    return requestParameter(std::move(target), {}, {}, false, std::move(completion));
}

DeviceParameterResult FramegrabberSourceController::requestWriteParameter(
    DeviceParameterTarget target, DeviceParameterValue value,
    std::optional<std::uint64_t> expectedRevision, IDeviceParameterControl::Completion completion)
{
    return requestParameter(std::move(target), std::move(value), expectedRevision, true,
        std::move(completion));
}

DeviceParameterResult FramegrabberSourceController::requestExecuteParameter(
    DeviceParameterTarget target, std::optional<std::uint64_t> expectedRevision,
    IDeviceParameterControl::Completion completion)
{
    return requestParameter(std::move(target), {}, expectedRevision, true, std::move(completion));
}

DeviceParameterResult FramegrabberSourceController::requestParameterPage(
    DeviceParameterQueryFilter filter,
    std::optional<DeviceParameterQueryContinuation> continuation,
    PageCompletion completion)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!completion) return failure(Error::InvalidArgument, "A completion is required.");
    std::string requestReason;
    if (!deviceParameterQueryRequestValid(filter, continuation, &requestReason))
        return failure(Error::InvalidArgument,
            requestReason.empty() ? "The parameter query request is invalid." : requestReason);
    if (!_sessionAvailable.load(std::memory_order_acquire)
        || (_backend.isOpened && !_backend.isOpened()))
        return failure(Error::Disconnected, "No applet is loaded.");
    if (filter.connectionId != connectionId().toStdString())
        return failure(Error::Conflict, "Connection generation is not active.");
    {
        std::lock_guard<std::mutex> lock(_observationMutex);
        if (_inventoryRevisionExhausted)
            return failure(Error::BackendFailure,
                "The parameter inventory revision space is exhausted.");
    }
    if (workerBusy() || (_backend.tryBeginControl && !_backend.tryBeginControl()))
        return failure(Error::Busy, "Another frame grabber control operation is active.");

    _work = QtConcurrent::run([this, filter = std::move(filter),
                               continuation = std::move(continuation),
                               completion = std::move(completion)] {
        const auto failedPage = [&filter](const Error error, std::string message,
                                          const std::uint64_t revision = 0,
                                          const std::uint64_t offset = 0) {
            DeviceParameterQueryPage page;
            page.result.error = error;
            page.result.message = std::move(message);
            page.result.effect = DeviceParameterEffect::None;
            page.result.descriptor.reset();
            page.connectionId = filter.connectionId;
            page.revision = revision;
            page.offset = offset;
            return page;
        };
        DeviceParameterQueryPage page;
        try
        {
            if (connectionId().toStdString() != filter.connectionId)
            {
                page = failedPage(Error::Conflict,
                    "Connection generation changed during the parameter query.");
            }
            else
            {
                std::vector<std::string> orderedKeys;
                std::set<std::string> seen;

                const auto registerKey = [&](const std::string& scope, const std::string& name) {
                    const std::string key = filter.connectionId + "/" + scope + "/" + name;
                    if (!seen.insert(key).second) return;
                    if (scope.size() > deviceParameterQueryScopeLimit
                        || name.size() > deviceParameterQueryNameLimit)
                        return;
                    if (filter.name.empty() || name == filter.name)
                        orderedKeys.push_back(key);
                };
                const auto observeAppletScope = [&](const unsigned int dmaIndex) {
                    const std::string scope = appletScope(dmaIndex);
                    const auto model = _backend.appletFeatureModel
                        ? _backend.appletFeatureModel(dmaIndex)
                        : std::vector<Framegrabber::AppletFeatureNode>{};
                    std::vector<std::string> path;
                    std::vector<std::string> scopeKeys;
                    std::function<void(const std::vector<Framegrabber::AppletFeatureNode>&)> flatten =
                        [&](const std::vector<Framegrabber::AppletFeatureNode>& nodes) {
                            for (const auto& node : nodes)
                            {
                                if (node.kind == FeatureKind::Category)
                                {
                                    const std::string segment =
                                        node.displayName.empty() ? node.name : node.displayName;
                                    if (path.size() < deviceParameterCategoryDepthLimit
                                        && !segment.empty()
                                        && segment.size() <= deviceParameterCategorySegmentLimit)
                                    {
                                        path.push_back(segment);
                                        flatten(node.children);
                                        path.pop_back();
                                    }
                                    continue;
                                }
                                if (!parameterKind(node.kind)) continue;
                                const std::string name = accessName(node);
                                (void)observeParameter(node, dmaIndex, filter.connectionId, path);
                                scopeKeys.push_back(filter.connectionId + "/" + scope + "/" + name);
                                registerKey(scope, name);
                            }
                        };
                    flatten(model);
                    markScopeOrder(filter.connectionId, scope, std::move(scopeKeys));
                };
                const auto observeCameraScope = [&](const Transport transport,
                                                    const unsigned int dmaIndex) {
                    const std::string scope = cameraScope(transport, dmaIndex);
                    const auto declarations =
                        cameraDeclarations(transport, dmaIndex, filter.connectionId);
                    std::vector<std::string> scopeKeys;
                    if (declarations)
                    {
                        for (const auto& declaration : *declarations)
                        {
                            (void)observeCameraParameter(declaration, transport, dmaIndex,
                                filter.connectionId);
                            scopeKeys.push_back(filter.connectionId + "/" + scope + "/"
                                + declaration.name);
                            registerKey(scope, declaration.name);
                        }
                    }
                    markScopeOrder(filter.connectionId, scope, std::move(scopeKeys));
                };

                const std::vector<std::string> liveScopesList = liveScopeOrder();
                const std::set<std::string> liveScopes(liveScopesList.begin(),
                    liveScopesList.end());
                if (filter.scope.empty())
                {
                    for (const auto& scope : liveScopesList)
                    {
                        if (const auto appletDma = parseAppletScope(scope))
                            observeAppletScope(*appletDma);
                        else if (const auto camera = parseCameraScope(scope))
                            observeCameraScope(camera->transport, camera->dmaIndex);
                    }
                    markWildcardScopeOrder(filter.connectionId, liveScopesList);
                }
                else if (liveScopes.count(filter.scope))
                {
                    if (const auto appletDma = parseAppletScope(filter.scope))
                        observeAppletScope(*appletDma);
                    else if (const auto camera = parseCameraScope(filter.scope))
                        observeCameraScope(camera->transport, camera->dmaIndex);
                }
                pruneScopeBaselines(filter.connectionId, liveScopes);

                if (connectionId().toStdString() != filter.connectionId)
                {
                    page = failedPage(Error::Conflict,
                        "Connection generation changed during the parameter query.");
                }
                else
                {
                    std::lock_guard<std::mutex> lock(_observationMutex);
                    retainLiveGenerationLocked(filter.connectionId);
                    bool purged = false;
                    for (auto it = _observations.begin(); it != _observations.end();)
                    {
                        const auto& target = it->second.target;
                        if (target.connectionId == filter.connectionId
                            && (filter.scope.empty() || target.scope == filter.scope)
                            && !seen.count(it->first))
                        {
                            it = _observations.erase(it);
                            purged = true;
                        }
                        else
                        {
                            ++it;
                        }
                    }
                    if (purged)
                        (void)bumpInventoryRevisionLocked(filter.connectionId);
                    std::uint64_t revision = 0;
                    bool accepted = false;
                    if (!ensureInventoryRevisionLocked(filter.connectionId, &revision))
                    {
                        page = failedPage(Error::BackendFailure,
                            "The parameter inventory revision space is exhausted.");
                    }
                    else
                    {
                        accepted = true;
                    }
                    std::uint64_t offset = 0;
                    if (accepted && continuation)
                    {
                        if (continuation->revision != revision)
                        {
                            page = failedPage(Error::Conflict,
                                "The parameter inventory revision changed.", revision,
                                continuation->nextOffset);
                            accepted = false;
                        }
                        else if (continuation->nextOffset >= orderedKeys.size())
                        {
                            page = failedPage(Error::Conflict,
                                "The parameter query continuation offset is stale.", revision,
                                continuation->nextOffset);
                            accepted = false;
                        }
                        else
                        {
                            offset = continuation->nextOffset;
                        }
                    }
                    if (accepted)
                    {
                        const auto start = static_cast<std::size_t>(offset);
                        const std::size_t count = std::min(
                            orderedKeys.size() - start, deviceParameterQueryPageLimit);
                        page.result.error = Error::None;
                        page.result.effect = DeviceParameterEffect::None;
                        page.result.descriptor.reset();
                        page.connectionId = filter.connectionId;
                        page.revision = revision;
                        page.offset = offset;
                        page.parameters.reserve(count);
                        for (std::size_t index = 0; index < count; ++index)
                        {
                            const auto found = _observations.find(orderedKeys[start + index]);
                            if (found == _observations.end())
                            {
                                page = failedPage(Error::BackendFailure,
                                    "The parameter query lost an observed descriptor.",
                                    revision, offset);
                                break;
                            }
                            page.parameters.push_back(found->second);
                        }
                        if (page.result.error == Error::None
                            && start + count < orderedKeys.size())
                        {
                            page.continuation = DeviceParameterQueryContinuation{
                                filter, revision, static_cast<std::uint64_t>(start + count)};
                        }
                    }
                }
            }
        }
        catch (const std::exception& error)
        {
            page = failedPage(Error::BackendFailure,
                std::string("Parameter query failed: ") + error.what());
        }
        catch (...)
        {
            page = failedPage(Error::BackendFailure, "Unexpected parameter query failure.");
        }
        std::string pageReason;
        if (!deviceParameterQueryPageValid(filter, continuation, page, &pageReason))
        {
            page = failedPage(Error::BackendFailure,
                "The parameter query produced an invalid page"
                    + (pageReason.empty() ? std::string(".") : ": " + pageReason));
        }
        if (_backend.endControl) _backend.endControl();
        complete(completion, std::move(page));
    });
    return {};
}

DeviceParameterResult FramegrabberSourceController::requestParameter(
    DeviceParameterTarget target, std::optional<DeviceParameterValue> value,
    std::optional<std::uint64_t> revision, const bool mutate,
    IDeviceParameterControl::Completion completion)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!completion) return failure(Error::InvalidArgument, "A completion is required.");
    for (const auto* field : {&target.connectionId, &target.scope, &target.name})
        if (field->empty() || field->find('\0') != std::string::npos)
            return failure(Error::InvalidArgument, "Exact target fields are required.");
    const auto appletDma = parseAppletScope(target.scope);
    const auto camera = parseCameraScope(target.scope);
    if (!appletDma && !camera)
        return failure(Error::Unsupported, "An exact Applet:<dma> or Camera:<transport>:<dma> scope is required.");
    if (!target.selectors.empty())
        return failure(Error::InvalidArgument, "Frame grabber parameters have no selectors.");
    if (!_sessionAvailable.load(std::memory_order_acquire)
        || (_backend.isOpened && !_backend.isOpened()))
        return failure(Error::Disconnected, "No applet is loaded.");
    if (target.connectionId != connectionId().toStdString())
        return failure(Error::Conflict, "Connection generation is not active.");
    if (camera)
    {
        bool supported = false;
        if (_backend.cameraCapabilities)
            for (const auto& capability : _backend.cameraCapabilities())
                if (capability.transport == camera->transport && capability.canReadFeatures)
                    supported = true;
        if (!supported) return failure(Error::NotFound, "The camera transport has no feature tree.");
    }
    if (workerBusy() || (_backend.tryBeginControl && !_backend.tryBeginControl()))
        return failure(Error::Busy, "Another frame grabber control operation is active.");

    _work = QtConcurrent::run([this, target = std::move(target), value = std::move(value), revision,
                               mutate, appletDma, camera,
                               completion = std::move(completion)] {
        DeviceParameterResult result;
        bool dispatched = false;
        const Transport transport = camera ? camera->transport : Transport::None;
        const unsigned int dma = camera ? camera->dmaIndex : *appletDma;
        try {
            if (camera)
            {
                const auto declarations = cameraDeclarations(transport, dma, target.connectionId);
                const auto* feature = declarations ? findCameraFeature(*declarations, target.name) : nullptr;
                if (!feature) {
                    result = failure(Error::NotFound, "Camera feature was not found.");
                } else {
                    std::string gateError;
                    auto current = observeCameraParameter(*feature, transport, dma,
                        target.connectionId, &gateError);
                    result.descriptor = current;
                    if (!mutate) {
                        if (!current.available) result.error = Error::Unavailable;
                        else if (!current.readable) result.error = Error::Unreadable;
                        else if (!current.observationError.empty()) result.error = Error::BackendFailure;
                    } else {
                        if (!gateError.empty()) {
                            result.error = Error::BackendFailure;
                            result.message = gateError;
                        } else {
                            result.error = validateDeviceParameterWrite(current, target, value, revision);
                        }
                        Framegrabber::ParameterValue sdkValue = std::int64_t{0};
                        if (result.error == Error::None && current.kind != Kind::Command) {
                            switch (current.kind) {
                            case Kind::Integer: sdkValue = std::get<std::int64_t>(*value); break;
                            case Kind::Boolean: sdkValue = std::int64_t(std::get<bool>(*value) ? 1 : 0); break;
                            case Kind::Enumeration: sdkValue = std::get<std::string>(*value); break;
                            case Kind::Float: sdkValue = std::get<double>(*value); break;
                            case Kind::String: sdkValue = std::get<std::string>(*value); break;
                            case Kind::Command: break;
                            }
                        }
                        if (result.error == Error::None) {
                            dispatched = true;
                            const bool applied = current.kind == Kind::Command
                                ? (_backend.executeCameraCommand
                                    && _backend.executeCameraCommand(transport, dma, target.name))
                                : (_backend.setCameraFeature
                                    && _backend.setCameraFeature(transport, dma, target.name, sdkValue, true));
                            result.effect = applied ? DeviceParameterEffect::Applied : DeviceParameterEffect::None;
                            if (!applied) {
                                result.error = Error::BackendFailure;
                                result.message = "The SDK rejected the camera write.";
                            }
                            result.descriptor.reset();
                            const auto refreshed = cameraDeclarations(transport, dma,
                                target.connectionId);
                            if (const auto* after = refreshed
                                    ? findCameraFeature(*refreshed, target.name) : nullptr)
                                result.descriptor = observeCameraParameter(*after, transport, dma,
                                    target.connectionId);
                        }
                    }
                    if (result.error != Error::None && result.message.empty())
                        result.message = "Parameter access, value, connection or revision validation failed.";
                }
            }
            else
            {
                const auto model = _backend.appletFeatureModel
                    ? _backend.appletFeatureModel(dma) : std::vector<Framegrabber::AppletFeatureNode>{};
                std::vector<std::string> categoryPath;
                const auto* node = findNode(model, target.name, &categoryPath);
                if (!node) result = failure(Error::NotFound, "Parameter was not found.");
                else if (!parameterKind(node->kind)) result = failure(Error::Unsupported, "Feature is not a typed parameter.");
                else {
                    auto current = observeParameter(*node, dma, target.connectionId, categoryPath);
                    result.descriptor = current;
                    if (!mutate) {
                        if (!current.available) result.error = Error::Unavailable;
                        else if (!current.readable) result.error = Error::Unreadable;
                        else if (!current.observationError.empty()) result.error = Error::BackendFailure;
                    } else {
                        // Fresh validation against the observed descriptor, then one SDK write.
                        result.error = validateDeviceParameterWrite(current, target, value, revision);
                        Framegrabber::ParameterValue sdkValue = std::int64_t{0};
                        if (result.error == Error::None && current.kind != Kind::Command) {
                            const auto prototype = _backend.appletParameterPrototype
                                ? _backend.appletParameterPrototype(node->parameterId, dma)
                                : std::optional<Framegrabber::ParameterValue>{};
                            const bool typeMatches = prototype.has_value()
                                && parameterPrototypeMatches(*prototype, current.kind);
                            bool converted = typeMatches;
                            if (converted) {
                                sdkValue = *prototype;
                                switch (current.kind) {
                                case Kind::Integer: converted = assignInteger(sdkValue, std::get<std::int64_t>(*value)); break;
                                case Kind::Boolean: converted = assignInteger(sdkValue, std::get<bool>(*value) ? 1 : 0); break;
                                case Kind::Enumeration: {
                                    converted = false;
                                    for (const auto& entry : node->enumEntries)
                                        if (entry.name == std::get<std::string>(*value))
                                            converted = assignInteger(sdkValue, entry.value);
                                    break;
                                }
                                case Kind::Float:
                                    if (auto* number = std::get_if<double>(&sdkValue)) *number = std::get<double>(*value);
                                    else converted = false;
                                    break;
                                case Kind::String:
                                    if (auto* textValue = std::get_if<std::string>(&sdkValue)) *textValue = std::get<std::string>(*value);
                                    else converted = false;
                                    break;
                                case Kind::Command: break;
                                }
                            }
                            if (!prototype) {
                                result.error = _backend.isOpened && !_backend.isOpened()
                                    ? Error::Disconnected : Error::Unsupported;
                                result.message = _backend.isOpened && !_backend.isOpened()
                                    ? "The applet closed before the SDK parameter type was resolved."
                                    : "The SDK parameter type is not supported.";
                            } else if (!typeMatches) {
                                result.error = Error::Unsupported;
                                result.message = "The SDK parameter type does not match the descriptor kind.";
                            } else if (!converted) {
                                result.error = Error::InvalidArgument;
                                result.message = "The value is not representable by the SDK parameter type.";
                            }
                        }
                        if (result.error == Error::None) {
                            dispatched = true;
                            int sdkResult = FG_OK;
                            const bool applied = current.kind == Kind::Command
                                ? (_backend.executeAppletCommand
                                    && _backend.executeAppletCommand(dma, node->parameterId, &sdkResult))
                                : (_backend.setAppletParameter
                                    && _backend.setAppletParameter(node->parameterId, dma, sdkValue, true, false, &sdkResult));
                            result.effect = applied ? DeviceParameterEffect::Applied : DeviceParameterEffect::None;
                            if (!applied) {
                                result.error = Error::BackendFailure;
                                result.message = "The SDK rejected the write: "
                                    + std::string(Fg_getErrorDescription(nullptr, sdkResult))
                                    + " (" + std::to_string(sdkResult) + ").";
                            }
                            // Report actual readback after the effect, not the requested value.
                            result.descriptor.reset();
                            const auto refreshed = _backend.appletFeatureModel
                                ? _backend.appletFeatureModel(dma)
                                : std::vector<Framegrabber::AppletFeatureNode>{};
                            std::vector<std::string> refreshedPath;
                            if (const auto* after = findNode(refreshed, target.name, &refreshedPath))
                                result.descriptor = observeParameter(*after, dma, target.connectionId, refreshedPath);
                        }
                    }
                    if (result.error != Error::None && result.message.empty())
                        result.message = "Parameter access, value, connection or revision validation failed.";
                }
            }
        } catch (const std::exception& error) {
            result.error = Error::BackendFailure;
            result.message = error.what();
            if (dispatched && result.effect != DeviceParameterEffect::Applied) {
                result.effect = DeviceParameterEffect::Unknown;
                result.descriptor.reset();
            }
        } catch (...) {
            result.error = Error::BackendFailure;
            result.message = "Unexpected parameter backend failure.";
            if (dispatched && result.effect != DeviceParameterEffect::Applied) {
                result.effect = DeviceParameterEffect::Unknown;
                result.descriptor.reset();
            }
        }
        if (dispatched && result.effect != DeviceParameterEffect::None)
            bumpInventoryRevision(target.connectionId);
        if (_backend.endControl) _backend.endControl();
        if (dispatched && appletDma)
            trackAppletParameterEffect(result.effect);
        if (dispatched) wakeObservation(false);
        complete(completion, std::move(result));
    });
    return {};
}

DeviceParameterResult FramegrabberSourceController::requestParameterChanges(
    std::string connectionId, std::string subscriptionId, ChangeListener delivery)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (validateDeviceParameterSubscription(connectionId, subscriptionId) != Error::None || !delivery)
        return failure(Error::InvalidArgument, "The parameter change subscription identity is invalid.");
    if (!_sessionAvailable.load(std::memory_order_acquire))
        return failure(Error::Unavailable, "The frame grabber session has ended.");
    if (_backend.isOpened && !_backend.isOpened())
        return failure(Error::Disconnected, "No applet is loaded.");
    if (connectionId != this->connectionId().toStdString())
        return failure(Error::Conflict, "Connection generation is not active.");
    const auto added = _notifications.add(std::move(connectionId), std::move(subscriptionId),
        std::move(delivery));
    if (added.error == Error::None) wakeObservation(true);
    return added;
}

DeviceParameterResult FramegrabberSourceController::releaseParameterChanges(
    std::string connectionId, std::string subscriptionId, IDeviceParameterControl::Completion completion)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!completion) return failure(Error::InvalidArgument, "A completion is required.");
    if (validateDeviceParameterSubscription(connectionId, subscriptionId) != Error::None)
        return failure(Error::InvalidArgument, "The parameter change subscription identity is invalid.");
    const auto removed = _notifications.remove(connectionId, subscriptionId);
    if (removed.error != Error::None) return removed;
    complete(completion, DeviceParameterResult{});
    return {};
}
