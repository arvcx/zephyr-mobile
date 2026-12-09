#include "UI/LicenseDialog.hpp"

#include <algorithm>
#include <utility>

#include <imgui.h>

#include "Core/TaskManager.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

void LicenseDialog::draw(std::shared_ptr<net::LicenseService> service, core::TaskManager& tasks) {
    if (service == nullptr) {
        return;
    }
    // A worker that finished while the popup was closed still has to be drained,
    // or its result is lost and the next open would show a stale busy state.
    poll();
    if (awaitingApproval_ && !busy_ && std::chrono::steady_clock::now() >= nextApprovalPoll_ &&
        !beginExchange(service, tasks, code_, Mode::PollApproval)) {
        awaitingApproval_ = false;
    }
    if (!open_) {
        return;
    }

    const net::LicenseState active = service->describeActive();

    ImGui::SetNextWindowSize(ImVec2(460.0f, 0.0f), ImGuiCond_Appearing);
    // Fixed dialog: no resize grip, no collapse, no move, no saved geometry. It
    // is a popup over the app, not a panel the user arranges.
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    if (!ImGui::Begin("##license_dialog", &open_, flags)) {
        ImGui::End();
        return;
    }

    // ---------------------------------------------------------------------
    // Current license. Read-only: this is the answer to "what am I running
    // under", and it comes from the service rather than from the config.
    // ---------------------------------------------------------------------
    formSection("Current license");
    formValue("licensee", active.licensee.empty() ? "(unnamed)" : active.licensee);
    formValue("edition", active.edition.empty() ? "(unknown)" : active.edition);
    formValue("expires", licenseExpiryText(active.expiresAt));
    // The days-left row is the one a user actually reads. Three cases, each
    // stated plainly: perpetual, counting down, and lapsed.
    if (active.expiresAt <= 0) {
        formValue("time left", "perpetual");
    } else if (active.daysRemaining < 0) {
        formValue("time left", "expired", StatusKind::Error);
    } else if (active.daysRemaining <= 7) {
        formValue("time left",
                  std::to_string(active.daysRemaining) +
                      (active.daysRemaining == 1 ? " day" : " days"),
                  StatusKind::Warning);
    } else {
        formValue("time left", std::to_string(active.daysRemaining) + " days");
    }
    formValue("bot limit",
              active.maxBots > 0 ? std::to_string(active.maxBots) : std::string("unlimited"));
    if (active.offlineGrace) {
        // Worth stating plainly rather than as a dot: the app is running on a
        // locally verified envelope because the server could not be reached, and
        // that is a different situation from being licensed.
        formValue("status", "offline, license still valid", StatusKind::Warning);
    } else if (active.nextHeartbeatSeconds > 0) {
        formValue("next check", "in " + std::to_string(active.nextHeartbeatSeconds) + "s");
    }
    formValue("server", service->baseUrl());

    ImGui::Spacing();

    // ---------------------------------------------------------------------
    // Extend with a one-time key. The key is minted by the seller's Discord bot
    // and adds days to this license; it is not a replacement code. This is the
    // path a user takes when they are running low or already lapsed.
    // ---------------------------------------------------------------------
    const bool locked = busy_ || awaitingApproval_;
    formSection("Extend");
    mutedText("Have an extend key? Enter it to add days to this license.");
    ImGui::BeginDisabled(locked);
    if (textField("##extend_key", extendKey_, "EXT-XXXXX-XXXXX-XXXXX-XXXXX-XXXXX")) {
        status_.clear();
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(locked || extendKey_.empty());
    const bool extend = ImGui::Button("Add days", ImVec2(-1.0f, 0.0f));
    ImGui::EndDisabled();
    if (extend && beginExchange(service, tasks, extendKey_, Mode::Extend)) {
        status_ = "Applying extend key...";
        statusKind_ = StatusKind::Neutral;
    }

    // ---------------------------------------------------------------------
    // Redeem a code. This is the gate's own exchange; the popup only exists so a
    // signed-in user can swap codes without signing out first.
    // ---------------------------------------------------------------------
    formSection("Redeem a different code");
    ImGui::BeginDisabled(locked);
    if (textField("license_code", code_, "license code")) {
        status_.clear();
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(locked || code_.empty());
    const bool redeem = ImGui::Button("Redeem", ImVec2(-1.0f, 0.0f));
    ImGui::EndDisabled();
    if (redeem && beginExchange(service, tasks, code_, Mode::Redeem)) {
        status_ = "Redeeming...";
        statusKind_ = StatusKind::Neutral;
    }

    if (!status_.empty()) {
        ImGui::Spacing();
        coloredText(status_, statusKind_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::BeginDisabled(locked);
    if (ImGui::Button("Sign out", ImVec2(-1.0f, 0.0f))) {
        // Forgetting the license is immediate and local, so it does not go on the
        // task pool. The gate comes back on the next frame, because UIManager
        // re-derives "signed in" from the license manager every frame and this
        // just cleared it.
        service->signOut();
        status_.clear();
        code_.clear();
        extendKey_.clear();
    }
    ImGui::EndDisabled();

    ImGui::End();
}

bool LicenseDialog::beginExchange(std::shared_ptr<net::LicenseService> service,
                                  core::TaskManager& tasks, const std::string& value,
                                  Mode mode) {
    if (busy_ || value.empty()) {
        return false;
    }
    // Both captures are by value. The service is shared, so it survives the
    // window closing; the slot is shared, so the result survives this object
    // being destroyed before the HTTP request comes back.
    auto slot = std::make_shared<Slot>();
    slot_ = slot;
    const core::Status queued = tasks.submit([service, value, mode, slot] {
        net::LicenseState result = mode == Mode::Extend ? service->extendWithKey(value)
                                                        : service->signIn(value, mode == Mode::PollApproval);
        {
            const std::lock_guard lock(slot->mutex);
            slot->state = std::move(result);
        }
        slot->finished.store(true, std::memory_order_release);
    });
    if (!queued.isOk()) {
        status_ = queued.error().toString();
        statusKind_ = StatusKind::Error;
        return false;
    }
    busy_ = true;
    return true;
}

void LicenseDialog::poll() {
    const std::shared_ptr<Slot> slot = slot_;
    if (slot == nullptr || !slot->finished.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    busy_ = false;
    net::LicenseState result;
    {
        const std::lock_guard lock(slot->mutex);
        result = slot->state;
    }
    slot_.reset();
    awaitingApproval_ = result.reason == "approval_pending";
    if (awaitingApproval_) {
        status_ = "Waiting for Discord approval. Check your DMs.";
        statusKind_ = StatusKind::Neutral;
        nextApprovalPoll_ = std::chrono::steady_clock::now() + net::kDiscordApprovalPollInterval;
        return;
    }

    if (result.active) {
        status_ = result.firstActivation ? "Activated. This license is now bound to this PC."
                                         : "License accepted.";
        statusKind_ = StatusKind::Success;
        // Nothing else to do here: the license manager is already holding the
        // verified envelope and UIManager re-derives "signed in" from it on the
        // next frame, so a successful redeem makes the gate go away by itself.
        extendKey_.clear();
        return;
    }
    status_ = result.message.empty() ? "the server refused the license" : result.message;
    statusKind_ = result.reason == "network" ? StatusKind::Warning : StatusKind::Error;
}

} // namespace zephyr::ui
