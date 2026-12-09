#pragma once

// Fleet-wide player roster, grouped by world.

#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class PlayerPanel {
public:
    void draw(PanelContext& context);

private:
    std::string filter_;
    bool onlyLocal_ = false;
    /// Set once the panel has read its settings from the configuration file.
    bool settingsSeeded_ = false;
};

} // namespace zephyr::ui
