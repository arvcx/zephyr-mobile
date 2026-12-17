#include "Bot/Automation/LiveDialogTask.hpp"
#include <algorithm>
#include <charconv>

namespace zephyr::bot {
namespace {
LiveDialogTask::Config bounded(LiveDialogTask::Config c) {
    c.actionDelayMs=std::clamp(c.actionDelayMs,200u,10000u);
    c.timeoutMs=std::clamp(c.timeoutMs,3000u,60000u);
    c.maxTurns=std::clamp(c.maxTurns,1u,1000u);
    c.maxConsecutiveFailures=std::clamp(c.maxConsecutiveFailures,1u,20u);
    c.maxNoProgress=std::clamp(c.maxNoProgress,1u,20u);
    c.minimumToolStock=std::clamp(c.minimumToolStock,1u,200u);
    return c;
}
std::optional<uint16_t> toolId(std::string_view id) {
    if(!id.starts_with("tool"))return {};
    id.remove_prefix(4);unsigned n=0;auto r=std::from_chars(id.data(),id.data()+id.size(),n);
    if(r.ec!=std::errc{}||r.ptr!=id.data()+id.size()||n==0||n>65535)return {};
    return static_cast<uint16_t>(n);
}
std::string fingerprint(const DialogRequest& d) {
    // Result prose changes on failed actions. Status rows and available callbacks
    // describe progress more accurately than the last result sentence.
    std::string out;
    for(const auto& row:d.rows) if(row.kind==DialogRequest::Row::Kind::Text) {
        const auto line=activity::normalized(row.text);
        if(line.starts_with("pulse:")||line.starts_with("temp:")||line.starts_with("incisions:")||line.find(" - life:")!=std::string::npos||line.starts_with("patient ")||line.starts_with("patient's "))out+=line+'\n';
    }
    if(out.empty())out=activity::normalized(d.text);
    for(const auto& b:d.buttons)if(!b.id.empty())out+='|'+b.id;
    return out;
}
}
LiveDialogTask::LiveDialogTask(Kind k):LiveDialogTask(k,Config{}) {}
LiveDialogTask::LiveDialogTask(Kind k,Config c):kind_(k),config_(bounded(c)) {}
const char* LiveDialogTask::phaseName(Phase s) {
    switch(s) {
    case Phase::Idle:return "Idle";case Phase::Starting:return "Starting";
    case Phase::WaitingForDialog:return "Waiting for dialog";case Phase::Evaluating:return "Evaluating";
    case Phase::ExecutingAction:return "Sending action";case Phase::WaitingForUpdate:return "Waiting for server";
    case Phase::Completed:return "Completed";case Phase::Failed:return "Failed";
    case Phase::Paused:return "Paused";case Phase::Stopped:return "Stopped";
    }return "Unknown";
}
LiveDialogTask::Choice LiveDialogTask::choose(Kind k,const DialogRequest& d) {
    return k==Kind::Surgery?activity::surgeryChoice(d,false):activity::crimeChoice(d);
}
std::string LiveDialogTask::fields(Kind k,const DialogRequest& d,std::string_view button) {
    if(button.empty()||button.find_first_of("|\r\n")!=std::string_view::npos || d.name!=(k==Kind::Surgery?"surgery":"crime_edit"))return {};
    if(std::none_of(d.buttons.begin(),d.buttons.end(),[&](const auto& b){return b.id==button;}))return {};
    if(k==Kind::Surgery && !toolId(button))return {};
    if(k==Kind::Crime && button!="passturn") {
        if(!button.starts_with("c"))return {};
        auto value=button.substr(1);unsigned n=0;auto r=std::from_chars(value.data(),value.data()+value.size(),n);
        if(r.ec!=std::errc{}||r.ptr!=value.data()+value.size()||n==0||n>65535)return {};
    }
    std::string out;
    if(k==Kind::Crime) {
        for(const auto key:{"tilex","tiley","state"}) {
            const auto n=activity::embeddedNumber(d,key);
            if(!n || (std::string_view(key)=="state" && *n!=1))return {};
            out+=std::string(key)+"|"+std::to_string(*n)+"|\n";
        }
    }
    return out+"buttonClicked|"+std::string(button);
}
LiveDialogTask::Outcome LiveDialogTask::outcome(Kind k,std::string_view message) {
    const auto t=activity::normalized(message);
    if(k==Kind::Surgery) {
        if(t.find("you saved your patient")!=std::string::npos)return Outcome::Success;
        for(const auto token:{"your medical license is revoked", "you are not allowed to perform surgery", "the patient has bled out", "the patient has succumbed", "you abandoned your patient", "you couldn't save them", "smashed your surgical robot"})
            if(t.find(token)!=std::string::npos)return Outcome::Failure;
    } else if(t.find("you are defeated")!=std::string::npos)return Outcome::Failure;
    return Outcome::None;
}
bool LiveDialogTask::skillFailure(std::string_view message) {
    const auto t=activity::normalized(message);
    for(const auto token:{"you electrocuted yourself", "you somehow managed to eat the sponge", "you end up inhaling all the anesthetic", "you somehow tied yourself up", "this will leave a nasty scar", "you scanned the nurse", "you spilled antiseptic", "you screwed it up", "skill fail"})if(t.find(token)!=std::string::npos)return true;
    return false;
}
void LiveDialogTask::hold(std::string reason) {
    progress_.paused=true;progress_.phase=Phase::Paused;progress_.status=std::move(reason);
}
TaskState LiveDialogTask::finish(Outcome result,std::string reason) {
    progress_.outcome=result;progress_.paused=false;
    progress_.phase=result==Outcome::Failure?Phase::Failed:Phase::Completed;
    progress_.status=std::move(reason);
    return result==Outcome::Failure?TaskState::Failed:TaskState::Completed;
}
void LiveDialogTask::accountInventory(Bot& bot) {
    if(!bot.inventoryReceived())return;
    const auto version=bot.inventory().version();
    if(version==inventoryVersion_)return;
    inventoryVersion_=version;
    std::map<uint16_t,uint32_t> current;
    for(const auto& item:bot.inventory().entries())current[item.id]=item.count;
    for(const auto& [id,count]:inventory_) {
        const auto found=current.find(id);const auto remaining=found==current.end()?0u:found->second;
        if(remaining<count)progress_.consumed[id]+=count-remaining;
    }
    for(const auto& [id,count]:current) {
        const auto found=inventory_.find(id);const auto previous=found==inventory_.end()?0u:found->second;
        if(count>previous)progress_.received[id]+=count-previous;
    }
    inventory_=std::move(current);
}
core::Status LiveDialogTask::start(Bot& bot) {
    std::lock_guard lock(mutex_);
    if(progress_.phase!=Phase::Idle)return Error(ErrorCode::INVALID_ARGUMENT,"Create a new task for each activity session");
    progress_.phase=Phase::Starting;
    const auto reject=[&](const char* text){progress_.status=text;progress_.phase=Phase::Failed;return Status(Error(ErrorCode::INVALID_ARGUMENT,text));};
    if(!bot.hasWorld() || !isOnline(bot.state()))return reject("Join a world before starting the activity");
    const auto d=bot.lastDialog();
    if(d.name!=(kind_==Kind::Surgery?"surgery":"crime_edit"))return reject("Open a surgery or an active Crime battle first");
    if(kind_==Kind::Crime && activity::embeddedNumber(d,"state")!=1)return reject("Select a deck and start the battle manually first");
    if(kind_==Kind::Crime) {
        const auto x=activity::embeddedNumber(d,"tilex"), y=activity::embeddedNumber(d,"tiley");
        if(!x || !y || *x>=bot.world().width() || *y>=bot.world().height())return reject("Battle target coordinates are missing, ambiguous or outside this world");
        crimeTarget_=std::pair{*x,*y};
    }
    if(!bot.inventoryReceived())return reject("Wait for server inventory before starting");
    world_=bot.world().name();
    worldGeneration_=bot.worldGeneration();
    consoleSequence_=bot.serverActivitySince(0).sequence;
    for(const auto& item:bot.inventory().entries())inventory_[item.id]=item.count;
    inventoryVersion_=bot.inventory().version();
    progress_.phase=Phase::WaitingForDialog;progress_.status="Ready to evaluate the current server dialog";
    return Status::ok();
}
TaskState LiveDialogTask::update(Bot& bot,uint64_t now) {
    std::lock_guard lock(mutex_);
    if(progress_.phase==Phase::Completed)return TaskState::Completed;
    if(progress_.phase==Phase::Failed)return TaskState::Failed;
    if(stopped_)return TaskState::Cancelled;
    if(!startedAt_)startedAt_=now;
    progress_.elapsedMs=now>=startedAt_?now-startedAt_:0;
    if(!bot.hasWorld() || !isOnline(bot.state()) || bot.world().name()!=world_ || bot.worldGeneration()!=worldGeneration_)return finish(Outcome::Failure,"Connection or world changed; start a new activity session");
    accountInventory(bot);
    const auto messages=bot.serverActivitySince(consoleSequence_);
    consoleSequence_=messages.sequence;
    for(const auto& [id,text]:messages.messages) {
        (void)id;
        const auto result=outcome(kind_,text);
        if(result!=Outcome::None)return finish(result,result==Outcome::Success?"Surgery completed (server confirmed)":"Activity failed (server confirmed)");
        if(deadline_ && skillFailure(text) && !failureSinceAction_) {
            failureSinceAction_=true;++progress_.skillFailures;++progress_.consecutiveFailures;
        }
    }
    if(messages.gap){hold("Server activity messages were lost; inspect and start a new session");return TaskState::Waiting;}
    if(progress_.paused)return TaskState::Waiting;
    if(progress_.consecutiveFailures>=config_.maxConsecutiveFailures){hold("Consecutive skill failure limit reached");return TaskState::Waiting;}
    const auto d=bot.lastDialog();
    if(d.sequence<=sequence_) {
        if(deadline_ && now>=deadline_)hold("No new server dialog before timeout; inspect manually before resuming");
        return TaskState::Waiting;
    }
    if(now<next_)return TaskState::Waiting;
    if(d.name!=(kind_==Kind::Surgery?"surgery":"crime_edit")){hold("Activity dialog changed; inspect before continuing");return TaskState::Waiting;}
    const auto terminal=outcome(kind_,d.text);
    if(terminal!=Outcome::None)return finish(terminal,terminal==Outcome::Success?"Surgery completed":"Defeated");
    if(deadline_ && skillFailure(d.text) && !failureSinceAction_) {
        failureSinceAction_=true;++progress_.skillFailures;++progress_.consecutiveFailures;
        if(progress_.consecutiveFailures>=config_.maxConsecutiveFailures) {
            hold("Consecutive skill failure limit reached");return TaskState::Waiting;
        }
    }
    if(kind_==Kind::Crime && activity::embeddedNumber(d,"state")!=1) {
        hold("Battle is no longer active; inspect the server result");return TaskState::Waiting;
    }
    if(kind_==Kind::Crime) {
        const auto x=activity::embeddedNumber(d,"tilex"), y=activity::embeddedNumber(d,"tiley");
        if(!x || !y || !crimeTarget_ || *crimeTarget_!=std::pair{*x,*y}) {
            hold("Battle target changed; start a new activity session");return TaskState::Waiting;
        }
    }
    progress_.patient=d.text;
    progress_.phase=Phase::Evaluating;
    if(progress_.turns>=config_.maxTurns){hold("Turn limit reached");return TaskState::Waiting;}
    auto decisionDialog=d;
    if(kind_==Kind::Surgery) {
        const auto patient=activity::surgeryPatient(d);
        if(patient && !patient->diagnosis.empty())diagnosis_=patient->diagnosis;
        else if(patient && !patient->undiagnosed && !diagnosis_.empty())decisionDialog.text+="\n"+diagnosis_;
        const bool offersFix=std::any_of(d.buttons.begin(),d.buttons.end(),[](const auto& b){const auto label=activity::normalized(b.label);return !b.id.empty()&&(label=="fix it"||label=="fix it!");});
        // This inference requires a new dialog, no skill failure, and unchanged
        // incision count. A returning Fix It button (e.g. Brainworms) takes precedence.
        if(pendingFix_ && patient && pendingFixIncisions_==patient->incisions && !failureSinceAction_ && !offersFix)fixed_=true;
        if(offersFix)fixed_=false;
    }
    const auto signature=fingerprint(d);
    if(signature==lastText_ && unchanged_>=config_.maxNoProgress){hold("Patient state did not progress across repeated actions");return TaskState::Waiting;}
    const auto choice=kind_==Kind::Surgery?activity::surgeryChoice(decisionDialog,fixed_):activity::crimeChoice(d);
    progress_.proposedAction=choice.button;progress_.status=choice.reason;
    if(choice.button.empty()){hold(choice.reason);return TaskState::Waiting;}
    if(choice.consumesTool) {
        const auto id=toolId(choice.button);
        if(!id || !bot.inventoryReceived() || bot.inventory().countOf(*id)<config_.minimumToolStock) {
            hold("Required surgical tool is missing or below minimum stock");return TaskState::Waiting;
        }
    }
    const auto reply=fields(kind_,d,choice.button);
    if(reply.empty()){hold("Invalid or ambiguous dialog response fields");return TaskState::Waiting;}
    progress_.phase=Phase::ExecutingAction;
    const auto sent=bot.replyToWrenchDialog(d.sequence,reply,ActionKind::Dialog);
    if(pacedOut(sent)){progress_.phase=Phase::Evaluating;return TaskState::Waiting;}
    if(!sent.isOk()){hold(sent.error().toString());return TaskState::Waiting;}
    if(!failureSinceAction_)progress_.consecutiveFailures=0;
    pendingFix_=kind_==Kind::Surgery && !choice.consumesTool;
    if(const auto patient=activity::surgeryPatient(d))pendingFixIncisions_=patient->incisions;
    failureSinceAction_=false;
    unchanged_=signature==lastText_?unchanged_+1:0;
    sequence_=d.sequence;lastText_=signature;lastButton_=choice.button;
    ++progress_.turns;deadline_=now+config_.timeoutMs;next_=now+config_.actionDelayMs;
    progress_.previousAction=choice.button;progress_.phase=Phase::WaitingForUpdate;
    progress_.history.push_back(std::to_string(progress_.turns)+": "+choice.button+" - "+choice.reason);
    if(progress_.history.size()>64)progress_.history.erase(progress_.history.begin());
    return TaskState::Waiting;
}
void LiveDialogTask::stop(Bot&) {
    std::lock_guard lock(mutex_);stopped_=true;
    if(progress_.phase!=Phase::Completed && progress_.phase!=Phase::Failed) {
        progress_.phase=Phase::Stopped;progress_.paused=false;progress_.status="Stopped; patient or battle remains under manual control";
    }
}
void LiveDialogTask::pause(bool value) {
    std::lock_guard lock(mutex_);
    if(stopped_ || progress_.phase==Phase::Completed || progress_.phase==Phase::Failed)return;
    if(value)hold("Paused by user");
    else {progress_.paused=false;progress_.phase=Phase::WaitingForDialog;progress_.status="Waiting for a newer server dialog; no action will be resent";deadline_=0;}
}
LiveDialogTask::Progress LiveDialogTask::progress()const {std::lock_guard lock(mutex_);return progress_;}
}
