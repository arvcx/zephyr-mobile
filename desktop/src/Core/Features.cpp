#include "Core/Features.hpp"

namespace zephyr::core {

const char* toString(Edition edition) noexcept {
    switch (edition) {
    case Edition::Development: return "development";
    case Edition::Free: return "free";
    case Edition::Pro: return "pro";
    case Edition::Ultimate: return "ultimate";
    }
    return "development";
}

const char* toString(Feature feature) noexcept {
    switch (feature) {
    case Feature::Core: return "core";
    case Feature::SingleBot: return "single_bot";
    case Feature::MultiBot: return "multi_bot";
    case Feature::Automation: return "automation";
    case Feature::Scripting: return "scripting";
    case Feature::AdvancedScripting: return "advanced_scripting";
    case Feature::WorldViewer: return "world_viewer";
    case Feature::ItemDatabase: return "item_database";
    case Feature::WorldExport: return "world_export";
    case Feature::PrioritySupport: return "priority_support";
    case Feature::Count: break;
    }
    return "unknown";
}

Edition requiredEdition(Feature feature) noexcept {
    switch (feature) {
    case Feature::Core:
    case Feature::Scripting:
    case Feature::SingleBot:
    // Owner decision (mobile): every automation feature is usable with any
    // active license, whatever its edition — an inactive license still
    // refuses everything via the license gate, not the edition check.
    case Feature::Automation:
        return Edition::Free;
    case Feature::WorldViewer:
    case Feature::ItemDatabase:
        return Edition::Pro;
    case Feature::MultiBot:
    case Feature::AdvancedScripting:
    case Feature::WorldExport:
    case Feature::PrioritySupport:
        return Edition::Ultimate;
    case Feature::Count:
        break;
    }
    return Edition::Ultimate;
}

void FeatureFlags::setEdition(Edition edition) noexcept {
    edition_ = edition;
    overrides_.fill(false);
    hasOverride_.fill(false);
}

void FeatureFlags::override(Feature feature, bool allowed) {
    const size_t index = static_cast<size_t>(feature);
    if (index >= overrides_.size()) {
        return;
    }
    overrides_[index] = allowed;
    hasOverride_[index] = true;
}

void FeatureFlags::setAllOverrides(bool allowed) {
    for (size_t i = 0; i < overrides_.size(); ++i) {
        overrides_[i] = allowed;
        hasOverride_[i] = true;
    }
}

std::string FeatureFlags::summary() const {
    std::string out = toString(edition_);
    out += ": ";
    bool first = true;
    for (size_t i = 0; i < static_cast<size_t>(Feature::Count); ++i) {
        if (i == static_cast<size_t>(Feature::Count)) {
            break;
        }
        const auto feature = static_cast<Feature>(i);
        if (!overridden(feature)) {
            continue;
        }
        if (!first) {
            out += ", ";
        }
        first = false;
        out += toString(feature);
    }
    return out;
}

} // namespace zephyr::core
