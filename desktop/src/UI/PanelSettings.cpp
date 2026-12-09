#include "UI/PanelSettings.hpp"

#include "Core/AppContext.hpp"
#include "UI/UINotify.hpp"

namespace zephyr::ui {

bool configBool(const core::AppContext& app, const std::string& key, bool fallback) {
    return app.config.getBool(key, fallback);
}

bool persistBool(core::AppContext& app, const std::string& key, bool value) {
    app.config.setBool(key, value);
    const core::Status saved = app.config.save(app.configPath());
    if (saved.isOk()) {
        return true;
    }
    // The file still holds the old value, so the panel has to show the old
    // value again: a toggle that claims to be on while the file says off is a
    // setting that lies.
    app.config.setBool(key, !value);
    notify(saved.error().toString(), StatusKind::Error);
    return false;
}

} // namespace zephyr::ui
