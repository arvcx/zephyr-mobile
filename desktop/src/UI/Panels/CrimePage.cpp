#include "UI/Panels/BotDetailPanel.hpp"
#include "Core/Application.hpp"
#include "Bot/BotManager.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/UITheme.hpp"
#include "UI/UINotify.hpp"
#include <imgui.h>
#include <algorithm>

namespace zephyr::ui {
void BotDetailPanel::drawCrime(bot::Bot& bot, PanelContext& context) {
    drawLiveActivity(bot, context, bot::LiveDialogTask::Kind::Crime);
}
void BotDetailPanel::drawLiveActivity(bot::Bot& bot, PanelContext& context, bot::LiveDialogTask::Kind kind) {
    using Task=bot::LiveDialogTask;
    const bool surgery=kind==Task::Kind::Surgery;
    if (const auto reason=bot::AutomationManager::disabledReason(surgery?"auto-surgery":"auto-crime"); !reason.empty()) {
        coloredText("Temporarily disabled pending verification",StatusKind::Warning,true);
        mutedText(std::string(reason),true);
        return;
    }
    auto& task=(surgery?surgeryTasks_:crimeTasks_)[bot.id()];
    auto* manager=bot.automation();
    if(!manager)return;
    const bool active=task && manager->hasTask(task);
    auto config=bot.configSnapshot();
    auto& settings=surgery?config.surgeryActivity:config.crimeActivity;
    mutedText(surgery ? "Open surgery manually, then Start. Keep the required tools in this bot's inventory." :
        "Select five cards and start a battle manually, then Start. Unknown villains pause for manual play.",true);
    if(ImGui::CollapsingHeader("Settings")) {
        ImGui::BeginDisabled(active);
        const auto input=[&](const char* label,uint32_t& value,int low,int high) {
            int edited=static_cast<int>(value);ImGui::SetNextItemWidth(space(30));
            if(!ImGui::InputInt(label,&edited))return false;
            value=static_cast<uint32_t>(std::clamp(edited,low,high));return true;
        };
        bool changed=input("Action delay (ms)",settings.actionDelayMs,200,10000);
        changed|=input("Response timeout (ms)",settings.timeoutMs,3000,60000);
        changed|=input("Maximum actions",settings.maxTurns,1,1000);
        changed|=input("No progress limit",settings.maxNoProgress,1,20);
        if(surgery) {
            changed|=input("Consecutive skill failures",settings.maxConsecutiveFailures,1,20);
            changed|=input("Minimum tool stock",settings.minimumToolStock,1,200);
        }
        if(changed) {
            bot.updateConfig(config);
            if(context.app && context.app->bots) {
                const auto saved=context.app->bots->save();
                if(!saved.isOk())notify(saved.error().toString(),StatusKind::Error);
            }
        }
        ImGui::EndDisabled();
    }
    if(!active) {
        const auto dialog=bot.lastDialog();
        const bool dialogReady=dialog.name==(surgery?"surgery":"crime_edit") &&
            (surgery || bot::activity::embeddedNumber(dialog,"state")==1);
        ImGui::BeginDisabled(!bot.hasWorld() || !bot.inventoryReceived() || !manager->idle() || !dialogReady);
        if(ImGui::Button("Start")) {
            task=std::make_shared<Task>(kind,settings);
            const auto result=manager->enqueue(task,1);
            if(!result.isOk())notify(result.error().toString(),StatusKind::Error);
        }
        ImGui::EndDisabled();
        if(!dialogReady)mutedText("Waiting for the matching active server dialog.",true);
    } else {
        const auto progress=task->progress();
        if(ImGui::Button(progress.paused?"Resume":"Pause"))task->pause(!progress.paused);
        ImGui::SameLine();
        if(ImGui::Button("Stop"))static_cast<void>(manager->cancelTask(task));
    }
    if(task) {
        const auto p=task->progress();
        ImGui::Separator();
        propertyRow("State",Task::phaseName(p.phase));
        coloredText(p.status,p.paused?StatusKind::Warning:StatusKind::Neutral,true);
        propertyRow("Actions",std::to_string(p.turns));
        propertyRow("Previous action",p.previousAction.empty()?"None":p.previousAction);
        propertyRow("Proposed action",p.proposedAction.empty()?"None":p.proposedAction);
        propertyRow("Duration",std::to_string(p.elapsedMs/1000)+" s");
        if(surgery) {
            propertyRow("Skill failures",std::to_string(p.skillFailures));
            if(const auto patient=bot::activity::surgeryPatient(bot.lastDialog())) {
                propertyRow("Diagnosis",patient->undiagnosed?"Not diagnosed":patient->diagnosis.empty()?"Unknown":patient->diagnosis);
                if(patient->temperature)ImGui::Text("Temperature: %.2f F",*patient->temperature);
                if(patient->incisions)propertyRow("Incisions",std::to_string(*patient->incisions));
            }
        } else if(const auto battle=bot::activity::crimePatient(bot.lastDialog())) {
            ImGui::Text("HP: %d / %d | %s: %d / %d",battle->player.hp,battle->player.maxHp,battle->villain.name.c_str(),battle->villain.hp,battle->villain.maxHp);
        }
        if(ImGui::CollapsingHeader("Observed inventory changes")) {
            const auto* items=bot.items();
            for(const auto& [id,count]:p.consumed)ImGui::Text("-%u %s (#%u)",count,items?items->nameOf(id).c_str():"Item",id);
            for(const auto& [id,count]:p.received)ImGui::Text("+%u %s (#%u)",count,items?items->nameOf(id).c_str():"Item",id);
            mutedText("These are observed changes; manual inventory actions can also affect the counts.",true);
        }
        if(ImGui::CollapsingHeader("Activity log"))for(const auto& line:p.history)ImGui::TextWrapped("%s",line.c_str());
        if(ImGui::CollapsingHeader("Server dialog"))ImGui::TextWrapped("%s",p.patient.c_str());
    }
    if(surgery && ImGui::CollapsingHeader("Surgical tools in inventory")) {
        const auto* items=bot.items();
        if(items)for(const auto& entry:bot.inventory().entries()) {
            const auto name=items->nameOf(entry.id);
            if(!name.starts_with("Surgical "))continue;
            static const char* tools[]={"Surgical Sponge","Surgical Scalpel","Surgical Anesthetic","Surgical Stitches","Surgical Antiseptic","Surgical Antibiotics","Surgical Splint","Surgical Pins","Surgical Clamp","Surgical Transfusion","Surgical Defibrillator","Surgical Ultrasound","Surgical Lab Kit","Surgical Love Mallet"};
            if(std::find(std::begin(tools),std::end(tools),name)!=std::end(tools))ImGui::Text("%s  x%u",name.c_str(),entry.count);
        }
    }
}
}
