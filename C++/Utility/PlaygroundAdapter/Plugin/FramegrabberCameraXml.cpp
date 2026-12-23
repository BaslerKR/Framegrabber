#include "FramegrabberCameraXml.h"

#include <cctype>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <utility>

namespace FramegrabberCameraXml
{
namespace
{

constexpr std::size_t kMaxCategoryDepth = 8;
constexpr std::size_t kMaxCategorySegment = 96;

struct Node
{
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<Node> children;
    std::string text;

    [[nodiscard]] const std::string* attribute(const std::string& name) const
    {
        for (const auto& [key, value] : attributes)
        {
            if (key == name) return &value;
        }
        return nullptr;
    }

    [[nodiscard]] const Node* child(const std::string& tag) const
    {
        for (const Node& candidate : children)
        {
            if (candidate.tag == tag) return &candidate;
        }
        return nullptr;
    }
};

[[nodiscard]] bool isSpace(const char value) noexcept
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

[[nodiscard]] std::string trimmed(std::string text)
{
    std::size_t first = 0;
    while (first < text.size() && isSpace(text[first])) ++first;
    std::size_t last = text.size();
    while (last > first && isSpace(text[last - 1])) --last;
    text.erase(last);
    text.erase(0, first);
    return text;
}

void appendUtf8(std::string& out, const std::uint32_t codePoint)
{
    if (codePoint < 0x80U)
    {
        out += static_cast<char>(codePoint);
    }
    else if (codePoint < 0x800U)
    {
        out += static_cast<char>(0xC0U | (codePoint >> 6U));
        out += static_cast<char>(0x80U | (codePoint & 0x3FU));
    }
    else if (codePoint < 0x10000U)
    {
        out += static_cast<char>(0xE0U | (codePoint >> 12U));
        out += static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (codePoint & 0x3FU));
    }
    else
    {
        out += static_cast<char>(0xF0U | (codePoint >> 18U));
        out += static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3FU));
        out += static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (codePoint & 0x3FU));
    }
}

void appendDecoded(std::string& out, const std::string& raw)
{
    for (std::size_t index = 0; index < raw.size(); ++index)
    {
        if (raw[index] != '&')
        {
            out += raw[index];
            continue;
        }
        const std::size_t end = raw.find(';', index + 1);
        if (end == std::string::npos || end - index > 12)
        {
            out += raw[index];
            continue;
        }
        const std::string entity = raw.substr(index + 1, end - index - 1);
        if (entity == "amp") out += '&';
        else if (entity == "lt") out += '<';
        else if (entity == "gt") out += '>';
        else if (entity == "quot") out += '"';
        else if (entity == "apos") out += '\'';
        else if (entity.size() > 1 && entity[0] == '#')
        {
            try
            {
                const bool hex = entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X');
                const auto codePoint = std::stoul(entity.substr(hex ? 2 : 1), nullptr, hex ? 16 : 10);
                appendUtf8(out, static_cast<std::uint32_t>(codePoint));
            }
            catch (...)
            {
                out += raw.substr(index, end - index + 1);
            }
        }
        else
        {
            out += raw.substr(index, end - index + 1);
        }
        index = end;
    }
}

/** A cursor over the XML text producing one element tree; invalid input yields no root. */
class Parser
{
public:
    explicit Parser(const std::string& xml) noexcept : m_xml(xml) {}

    [[nodiscard]] bool document(Node& root)
    {
        skipMiscellaneous();
        if (atEnd() || m_xml[m_index] != '<') return false;
        return element(root);
    }

private:
    [[nodiscard]] bool atEnd() const noexcept { return m_index >= m_xml.size(); }

    [[nodiscard]] bool startsWith(const std::string_view prefix) const noexcept
    {
        return m_xml.compare(m_index, prefix.size(), prefix) == 0;
    }

    void skipSpaces() noexcept
    {
        while (!atEnd() && isSpace(m_xml[m_index])) ++m_index;
    }

    /** Skips processing instructions, comments and doctypes around the document element. */
    void skipMiscellaneous()
    {
        for (;;)
        {
            skipSpaces();
            if (startsWith("<?"))
            {
                const std::size_t end = m_xml.find("?>", m_index + 2);
                m_index = end == std::string::npos ? m_xml.size() : end + 2;
            }
            else if (startsWith("<!--"))
            {
                const std::size_t end = m_xml.find("-->", m_index + 4);
                m_index = end == std::string::npos ? m_xml.size() : end + 3;
            }
            else if (startsWith("<!"))
            {
                // A doctype may carry an internal subset in brackets.
                std::size_t depth = 0;
                while (!atEnd())
                {
                    const char value = m_xml[m_index++];
                    if (value == '[') ++depth;
                    else if (value == ']') depth = depth > 0 ? depth - 1 : 0;
                    else if (value == '>' && depth == 0) break;
                }
            }
            else
            {
                return;
            }
        }
    }

    [[nodiscard]] std::string name()
    {
        const std::size_t first = m_index;
        while (!atEnd())
        {
            const char value = m_xml[m_index];
            if (isSpace(value) || value == '>' || value == '/' || value == '=' || value == '?') break;
            ++m_index;
        }
        return m_xml.substr(first, m_index - first);
    }

    [[nodiscard]] bool element(Node& node)
    {
        if (atEnd() || m_xml[m_index] != '<') return false;
        ++m_index;
        node.tag = name();
        if (node.tag.empty()) return false;

        for (;;)
        {
            skipSpaces();
            if (atEnd()) return false;
            if (startsWith("/>"))
            {
                m_index += 2;
                return true;
            }
            if (m_xml[m_index] == '>')
            {
                ++m_index;
                break;
            }
            std::string key = name();
            if (key.empty()) return false;
            skipSpaces();
            std::string value;
            if (!atEnd() && m_xml[m_index] == '=')
            {
                ++m_index;
                skipSpaces();
                if (atEnd() || (m_xml[m_index] != '"' && m_xml[m_index] != '\'')) return false;
                const char quote = m_xml[m_index++];
                const std::size_t end = m_xml.find(quote, m_index);
                if (end == std::string::npos) return false;
                appendDecoded(value, m_xml.substr(m_index, end - m_index));
                m_index = end + 1;
            }
            node.attributes.emplace_back(std::move(key), std::move(value));
        }

        for (;;)
        {
            if (atEnd()) return false;
            if (startsWith("</"))
            {
                m_index += 2;
                const std::string closing = name();
                skipSpaces();
                if (atEnd() || m_xml[m_index] != '>') return false;
                ++m_index;
                return closing == node.tag;
            }
            if (startsWith("<!--"))
            {
                const std::size_t end = m_xml.find("-->", m_index + 4);
                if (end == std::string::npos) return false;
                m_index = end + 3;
            }
            else if (startsWith("<![CDATA["))
            {
                const std::size_t end = m_xml.find("]]>", m_index + 9);
                if (end == std::string::npos) return false;
                node.text += m_xml.substr(m_index + 9, end - m_index - 9);
                m_index = end + 3;
            }
            else if (startsWith("<?"))
            {
                const std::size_t end = m_xml.find("?>", m_index + 2);
                if (end == std::string::npos) return false;
                m_index = end + 2;
            }
            else if (m_xml[m_index] == '<')
            {
                Node child;
                if (!element(child)) return false;
                node.children.push_back(std::move(child));
            }
            else
            {
                const std::size_t end = m_xml.find('<', m_index);
                const std::size_t stop = end == std::string::npos ? m_xml.size() : end;
                appendDecoded(node.text, m_xml.substr(m_index, stop - m_index));
                m_index = stop;
            }
        }
    }

    const std::string& m_xml;
    std::size_t m_index = 0;
};

[[nodiscard]] bool isFeatureTag(const std::string& tag) noexcept
{
    return tag == "Integer" || tag == "IntReg" || tag == "MaskedIntReg"
        || tag == "Float" || tag == "FloatReg"
        || tag == "Boolean"
        || tag == "String" || tag == "StringReg"
        || tag == "Enumeration"
        || tag == "Command";
}

[[nodiscard]] std::string childText(const Node& node, const std::string& tag)
{
    const Node* const found = node.child(tag);
    return found ? trimmed(found->text) : std::string{};
}

[[nodiscard]] std::string displayNameOf(const Node& node, const std::string& fallback)
{
    const std::string displayName = childText(node, "DisplayName");
    return displayName.empty() ? fallback : displayName;
}

struct Index
{
    std::unordered_map<std::string, const Node*> features;
    std::unordered_map<std::string, const Node*> categories;
    std::vector<std::pair<const Node*, std::string>> categoryOrder; // node, parent tag
};

void indexNode(const Node& node, const std::string& parentTag, Index& index)
{
    if (const std::string* const name = node.attribute("Name"); name && !name->empty())
    {
        if (node.tag == "Category")
        {
            index.categories[*name] = &node;
            index.categoryOrder.emplace_back(&node, parentTag);
        }
        else if (isFeatureTag(node.tag))
        {
            index.features[*name] = &node;
        }
    }
    for (const Node& child : node.children) indexNode(child, node.tag, index);
}

[[nodiscard]] std::string accessModeOf(const Node& feature, const Index& index)
{
    const std::string imposed = childText(feature, "ImposedAccessMode");
    if (!imposed.empty()) return imposed;
    const std::string direct = childText(feature, "AccessMode");
    if (!direct.empty()) return direct;
    const std::string value = childText(feature, "pValue");
    const std::string command = childText(feature, "pCommand");
    const auto found = index.features.find(value.empty() ? command : value);
    return found == index.features.end() ? std::string{} : childText(*found->second, "AccessMode");
}

[[nodiscard]] Visibility visibilityOf(const std::string& visibility) noexcept
{
    if (visibility == "Expert") return Visibility::Advanced;
    if (visibility == "Guru") return Visibility::Expert;
    if (visibility == "Invisible") return Visibility::Hidden;
    return Visibility::Basic;
}

void collectEnumEntries(const Node& node, std::vector<std::string>& entries)
{
    if (node.tag == "EnumEntry")
    {
        if (const std::string* const name = node.attribute("Name"); name && !name->empty())
        {
            entries.push_back(*name);
        }
    }
    for (const Node& child : node.children) collectEnumEntries(child, entries);
}

void collectCategory(
    const Index& index,
    const Node& category,
    std::vector<std::string> path,
    std::vector<Declaration>& declarations,
    std::set<std::string>& visiting)
{
    const std::string* const categoryNamePtr = category.attribute("Name");
    if (!categoryNamePtr || categoryNamePtr->empty()) return;
    const std::string categoryName = *categoryNamePtr;
    if (visiting.find(categoryName) != visiting.end()) return;
    visiting.insert(categoryName);
    if (categoryName != "Root")
    {
        const std::string segment = displayNameOf(category, categoryName);
        if (!segment.empty() && segment.size() <= kMaxCategorySegment
            && path.size() < kMaxCategoryDepth)
        {
            path.push_back(segment);
        }
    }

    for (const Node& child : category.children)
    {
        if (child.tag != "pFeature") continue;
        const std::string featureName = trimmed(child.text);
        const auto childCategory = index.categories.find(featureName);
        if (childCategory != index.categories.end())
        {
            collectCategory(index, *childCategory->second, path, declarations, visiting);
            continue;
        }
        const auto featureFound = index.features.find(featureName);
        if (featureFound == index.features.end()) continue;
        const Node& feature = *featureFound->second;
        if (path.size() > kMaxCategoryDepth) continue;

        Declaration declaration;
        declaration.name = featureName;
        declaration.tag = feature.tag;
        declaration.displayName = displayNameOf(feature, featureName);
        declaration.description = childText(feature, "Description");
        if (declaration.description.empty())
        {
            declaration.description = childText(feature, "ToolTip");
        }
        declaration.unit = childText(feature, "Unit");
        declaration.accessMode = accessModeOf(feature, index);
        declaration.visibility = visibilityOf(childText(feature, "Visibility"));
        declaration.implementedFeature = childText(feature, "pIsImplemented");
        declaration.lockedFeature = childText(feature, "pIsLocked");
        declaration.availableFeature = childText(feature, "pIsAvailable");
        declaration.categoryPath = path;
        collectEnumEntries(feature, declaration.enumEntries);
        declarations.push_back(std::move(declaration));
    }
    visiting.erase(categoryName);
}

} // namespace

std::vector<Declaration> parseDeclarations(const std::string& xml)
{
    std::vector<Declaration> declarations;
    if (xml.empty()) return declarations;
    Node root;
    if (!Parser(xml).document(root)) return declarations;

    Index index;
    indexNode(root, "", index);

    std::set<std::string> visiting;
    if (const auto rootCategory = index.categories.find("Root"); rootCategory != index.categories.end())
    {
        collectCategory(index, *rootCategory->second, {}, declarations, visiting);
    }
    else
    {
        for (const auto& [category, parentTag] : index.categoryOrder)
        {
            if (parentTag != "Categories") continue;
            collectCategory(index, *category, {}, declarations, visiting);
        }
    }
    return declarations;
}

} // namespace FramegrabberCameraXml
