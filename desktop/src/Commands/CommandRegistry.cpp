#include "Commands/CommandRegistry.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>

#include "Bot/BotManager.hpp"
#include "Core/Logger.hpp"
#include "Core/LicenseEndpoint.hpp"
#include "Core/Version.hpp"
#include "Network/LicenseService.hpp"
#include "Scripting/LuaManager.hpp"

namespace zephyr::commands {

namespace {
constexpr const char* kSubsystem = "commands";

/// Loopback default, matching the login gate. The gate and this command must
/// agree or a headless sign in would talk to a different server than the UI.
/// The literal lives obfuscated in Core/LicenseEndpoint.cpp, not here, and the
/// override lives in the secret store: the settings file beside the executable
/// is the user's to edit, and the licence server is not theirs to change.
}

CommandResult CommandResult::success(std::string text) {
    CommandResult result;
    result.ok = true;
    result.output = std::move(text);
    return result;
}

CommandResult CommandResult::failure(core::Error error) {
    CommandResult result;
    result.ok = false;
    result.error = std::move(error);
    result.output = result.error.toString();
    return result;
}

void CommandRegistry::registerCommand(Command command) {
    std::lock_guard lock(mutex_);
    const std::string name = command.name;
    commands_[name] = std::move(command);
}

bool CommandRegistry::has(const std::string& name) const {
    std::lock_guard lock(mutex_);
    return commands_.find(name) != commands_.end();
}

std::vector<CommandRegistry::Command> CommandRegistry::commands() const {
    std::lock_guard lock(mutex_);
    std::vector<Command> out;
    out.reserve(commands_.size());
    for (const auto& [name, command] : commands_) {
        static_cast<void>(name);
        out.push_back(command);
    }
    return out;
}

std::vector<std::string> CommandRegistry::names() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    out.reserve(commands_.size());
    for (const auto& [name, command] : commands_) {
        static_cast<void>(command);
        out.push_back(name);
    }
    return out;
}

std::vector<std::string> CommandRegistry::search(std::string_view prefix) const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [name, command] : commands_) {
        static_cast<void>(command);
        if (name.rfind(prefix, 0) == 0) {
            out.push_back(name);
        }
    }
    return out;
}

CommandResult CommandRegistry::execute(std::string_view line) const {
    std::istringstream stream{std::string(line)};
    std::string name;
    stream >> name;
    if (name.empty()) {
        return CommandResult::success("");
    }
    if (!name.empty() && name[0] == ':') {
        name.erase(0, 1);
    }

    std::vector<std::string> args;
    std::string argument;
    while (stream >> argument) {
        args.push_back(argument);
    }
    return execute(name, args);
}

CommandResult CommandRegistry::execute(const std::string& name,
                                       const std::vector<std::string>& args) const {
    Command command;
    {
        std::lock_guard lock(mutex_);
        const auto it = commands_.find(name);
        if (it == commands_.end()) {
            return CommandResult::failure(core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                                     "unknown command: " + name));
        }
        command = it->second;
    }
    if (!command.handler) {
        return CommandResult::failure(
            core::Error(core::ErrorCode::NOT_IMPLEMENTED, "command has no handler: " + name));
    }
    if (context_ == nullptr) {
        return CommandResult::failure(
            core::Error(core::ErrorCode::INVALID_ARGUMENT, "application context is unavailable"));
    }
    return command.handler(*context_, args);
}

void CommandRegistry::registerBuiltins() {
    registerCommand({"help", "help [command]", "list commands or show one", "core",
                     [this](core::AppContext& context, const std::vector<std::string>& args) {
                         (void)context;
                         if (args.empty()) {
                             std::ostringstream out;
                             for (const Command& command : commands()) {
                                 out << command.name << " — " << command.description << '\n';
                             }
                             return CommandResult::success(out.str());
                         }
                         for (const Command& command : commands()) {
                             if (command.name == args.front()) {
                                 return CommandResult::success(command.usage + "\n" +
                                                                command.description);
                             }
                         }
                         return CommandResult::failure(core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                                                  "no such command: " + args.front()));
                     }});

    registerCommand({"version", "version", "print the Zephyr version", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         (void)args;
                         std::ostringstream out;
                         out << ZEPHYR_DISPLAY_NAME << ' ' << ZEPHYR_VERSION_STRING << " ("
                             << context.runtime.platform().os << ", "
                             << context.runtime.platform().architecture << ", "
                             << context.runtime.platform().compiler << ')';
                         return CommandResult::success(out.str());
                     }});

    registerCommand({"wait", "wait <seconds>", "pause for a number of seconds", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         // A login is asynchronous: `bots start` returns as soon
                         // as the work is queued, and the answer only exists some
                         // seconds later. Without a way to wait, the only way to
                         // read a login result is to read it by eye.
                         if (args.empty()) {
                             return CommandResult::failure(core::Error(
                                 core::ErrorCode::INVALID_ARGUMENT, "usage: wait <seconds>"));
                         }
                         double seconds = 0.0;
                         try {
                             seconds = std::stod(args[0]);
                         } catch (const std::exception&) {
                             return CommandResult::failure(core::Error(
                                 core::ErrorCode::INVALID_ARGUMENT,
                                 "not a number of seconds: " + args[0]));
                         }
                         if (seconds < 0.0 || seconds > 3600.0) {
                             return CommandResult::failure(core::Error(
                                 core::ErrorCode::INVALID_ARGUMENT,
                                 "seconds must be between 0 and 3600"));
                         }
                         context.pumpFor(std::chrono::milliseconds(
                             static_cast<int64_t>(seconds * 1000.0)));
                         return CommandResult::success("waited " + args[0] + "s");
                     }});

    registerCommand({"status", "status", "show subsystem status", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         (void)args;
                         std::ostringstream out;
                         if (context.bots != nullptr) {
                             const bot::ManagerStats stats = context.bots->stats();
                             out << "bots: " << stats.online << '/' << stats.total
                                 << " online, " << stats.inWorld << " in world\n";
                         }
                         if (context.scripts != nullptr) {
                             out << "scripts: " << context.scripts->runningCount() << '/'
                                 << context.scripts->count() << " running\n";
                         }
                         out << "uptime: " << context.runtime.uptimeSeconds() << "s";
                         return CommandResult::success(out.str());
                     }});

    registerCommand({"save", "save", "persist configuration and bots", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         (void)args;
                         const core::Status status = context.saveAll();
                         if (!status.isOk()) {
                             return CommandResult::failure(status.error());
                         }
                         return CommandResult::success("configuration saved to " + context.configPath());
                     }});

    registerCommand({"bots",
                     "bots [list|add [name] [world]|start <id>|stop <id>|reconnect <id>"
                     "|warp <id> <world>|warp all <world>]",
                     "manage bot instances", "bots",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         if (context.bots == nullptr) {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::NOT_RUNNING, "bot manager unavailable"));
                         }
                          if (!args.empty() && args[0] == "add") {
                              // Credentials come from the environment, never from
                              // the command line: an argument is visible in `ps`
                              // and lands in the shell history. This is what makes
                              // a headless login possible at all, which is the only
                              // way to verify a login without a display.
                              const char* envUser = std::getenv("ZEPHYR_BOT_USERNAME");
                              const char* envPass = std::getenv("ZEPHYR_BOT_PASSWORD");
                              if (envUser == nullptr || *envUser == '\0' || envPass == nullptr ||
                                  *envPass == '\0') {
                                  return CommandResult::failure(core::Error(
                                      core::ErrorCode::BOT_CREDENTIALS_MISSING,
                                      "set ZEPHYR_BOT_USERNAME and ZEPHYR_BOT_PASSWORD"));
                              }
                               bot::BotConfig config;
                               config.name = args.size() > 1 && !args[1].empty() ? args[1] : envUser;
                               config.world = args.size() > 2 && !args[2].empty() ? args[2] : "START";
                               config.username = envUser;
                               config.password = envPass;
                               config.credentialKey = "bot." + config.username;
                               config.autoReconnect = true;
                               core::Result<uint32_t> id = context.bots->create(config);
                               if (id.hasError()) {
                                   return CommandResult::failure(id.error());
                               }
                               return CommandResult::success("created bot #" + std::to_string(id.value()));
                         }
                         if (args.empty() || args[0] == "list") {
                             std::ostringstream out;
                             for (const bot::BotSnapshot& snapshot : context.bots->snapshots()) {
                                 out << '#' << snapshot.id << ' ' << snapshot.name << " ["
                                     << bot::toString(snapshot.state) << "]";
                                 if (!snapshot.worldName.empty()) {
                                     out << " world=" << snapshot.worldName;
                                 }
                                 out << " ping=" << snapshot.pingMs << "ms\n";
                             }
                             return CommandResult::success(out.str());
                         }
if (args[0] == "warp" && args[1] == "all") {
                              if (args.size() < 3 || args[2].empty()) {
                                  return CommandResult::failure(core::Error(
                                      core::ErrorCode::INVALID_ARGUMENT,
                                      "usage: bots warp all <world>"));
                              }
                              const core::Status all = context.bots->warpAll(args[2]);
                              if (!all.isOk()) {
                                  return CommandResult::failure(all.error());
                              }
                              return CommandResult::success("warp all ok");
                          }
                          if (args.size() < 2) {
                               return CommandResult::failure(core::Error(
                                   core::ErrorCode::INVALID_ARGUMENT,
                                   "usage: bots <start|stop|reconnect|warp> <id> [world]"));
                           }
                          // Parse without throwing: a non-numeric id (for
                          // example `bots remove test`) must be a clean error,
                          // not an unhandled std::invalid_argument that takes
                          // the process down.
                          uint32_t id = 0;
                          {
                              const char* first = args[1].data();
                              const char* last = first + args[1].size();
                              const std::from_chars_result result =
                                  std::from_chars(first, last, id);
                              if (result.ec != std::errc() || result.ptr != last) {
                                  return CommandResult::failure(core::Error(
                                      core::ErrorCode::INVALID_ARGUMENT,
                                      "not a bot id: " + args[1]));
                              }
                          }
                          core::Status status = core::Status::ok();
                         if (args[0] == "start") {
                             status = context.bots->start(id);
                         } else if (args[0] == "stop") {
                             status = context.bots->stop(id);
} else if (args[0] == "reconnect") {
                              status = context.bots->reconnect(id);
                          } else if (args[0] == "warp") {
                              if (args.size() < 3 || args[2].empty()) {
                                  return CommandResult::failure(core::Error(
                                      core::ErrorCode::INVALID_ARGUMENT,
                                      "usage: bots warp <id> <world>"));
                              }
                              // remember = false: typing a world at the console
                              // is a one-off, and writing it into the bot's saved
                              // config would silently change where every future
                              // reconnect lands.
                              status = context.bots->warp(id, args[2], false);
                          } else {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                             "unknown action: " + args[0]));
                         }
                         if (!status.isOk()) {
                             return CommandResult::failure(status.error());
                         }
                         return CommandResult::success(args[0] + " ok");
                     }});

    registerCommand({"script", "script <run|stop|reload|list> [name]", "control Lua scripts", "scripts",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         if (context.scripts == nullptr) {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::NOT_RUNNING, "script manager unavailable"));
                         }
                         if (args.empty() || args[0] == "list") {
                             std::ostringstream out;
                             for (const scripting::ScriptInfo& info : context.scripts->infos()) {
                                 out << info.name << " [" << scripting::toString(info.state) << "] "
                                     << info.listeners << " listener(s)\n";
                             }
                             return CommandResult::success(out.str());
                         }
                         if (args.size() < 2) {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                             "usage: script <run|stop|reload> <name>"));
                         }
                         core::Status status = core::Status::ok();
                         if (args[0] == "run") {
                             status = context.scripts->run(args[1]);
                         } else if (args[0] == "stop") {
                             status = context.scripts->stop(args[1]);
                         } else if (args[0] == "reload") {
                             status = context.scripts->reloadScript(args[1]);
                         } else {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                             "unknown action: " + args[0]));
                         }
                         if (!status.isOk()) {
                             return CommandResult::failure(status.error());
                         }
                         return CommandResult::success(args[0] + " ok");
                     }});

    registerCommand({"log", "log [level]", "set the log level", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         core::LogLevel level = core::Logger::instance().level();
                         if (!args.empty() && !core::parseLogLevel(args.front(), level)) {
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                             "unknown log level: " + args.front()));
                         }
                         context.config.setString("logging.level", core::toString(level));
                         return CommandResult::success("log level is " + std::string(core::toString(level)));
                     }});

    registerCommand({"clear", "clear", "clear the console buffer", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         (void)context;
                         (void)args;
                         return CommandResult::success("console cleared");
                     }});

    registerCommand({"update", "update [check|status|set <url>]",
                     "check for a newer release or show the updater state", "core",
                     [](core::AppContext& context, const std::vector<std::string>& args) {
                         core::UpdateChecker& updater = context.updates;
                         const std::string action = args.empty() ? "check" : args.front();
                         if (action == "check") {
                             const core::Status result = updater.checkNow();
                             if (!result.isOk()) {
                                 return CommandResult::failure(result.error());
                             }
                             return CommandResult::success(
                                 "update check queued for " + updater.manifestUrl());
                         }
                         if (action == "status") {
                             std::ostringstream out;
                             out << "state: " << core::toString(updater.state()) << '\n'
                                 << "installed: " << updater.currentVersion() << '\n'
                                 << "manifest: "
                                 << (updater.manifestUrl().empty() ? "(disabled)"
                                                                   : updater.manifestUrl())
                                 << '\n';
                             if (const std::optional<core::ReleaseInfo> release = updater.release()) {
                                 out << "latest: " << release->version << '\n';
                             }
                             if (updater.lastError()) {
                                 out << "last error: " << updater.lastError().toString() << '\n';
                             }
                             return CommandResult::success(out.str());
                         }
                         if (action == "set") {
                             if (args.size() < 2) {
                                 return CommandResult::failure(
                                     core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                                 "usage: update set <manifest url>"));
                             }
                             context.config.setString("updates.manifest_url", args[1]);
                             updater.setManifestUrl(args[1]);
                             return CommandResult::success("update manifest is " + args[1]);
                         }
                         return CommandResult::failure(core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                                                  "unknown update action: " +
                                                                      action));
                     }});

    registerCommand({"license", "license <status|signin|signout|server> [value]",
                     "check, redeem or clear the license", "core",
                     [this](core::AppContext& context, const std::vector<std::string>& args) {
                         if (args.empty()) {
                             return CommandResult::success(
                                 "usage: license <status|signin|signout|server> [value]");
                         }
                         const std::string action = args.front();
                         net::LicenseService service(context.license, context.secrets, context.http,
                                                     core::licenseServerUrl(context.secrets));

                         if (action == "status") {
                             if (context.license.isActive()) {
                                 std::ostringstream out;
                                 out << "active: " << context.license.licensee() << " ("
                                     << core::toString(context.license.edition()) << "), max "
                                     << context.license.maxBots() << " bot(s)";
                                 return CommandResult::success(out.str());
                             }
                             return CommandResult::failure(
                                 core::Error(core::ErrorCode::LICENSE_NOT_ACTIVATED,
                                             "no active license: " +
                                                 std::string(core::toString(context.license.status()))));
                         }

                         if (action == "signin") {
                             if (args.size() < 2) {
                                 return CommandResult::failure(
                                     core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                                 "usage: license signin <code>"));
                             }
                             const net::LicenseState state = service.signIn(args[1]);
                             if (!state.active) {
                                 return CommandResult::failure(core::Error(
                                     core::ErrorCode::LICENSE_NOT_ACTIVATED, state.message));
                             }
                             std::ostringstream out;
                             out << "signed in as " << state.licensee << " (" << state.edition
                                 << "), max " << state.maxBots << " bot(s)"
                                 << (state.firstActivation ? ", bound to this machine" : "");
                             return CommandResult::success(out.str());
                         }

                         if (action == "signout") {
                             service.signOut();
                             return CommandResult::success("license cleared from this PC");
                         }

                         if (action == "server") {
                             if (args.size() < 2) {
                                 return CommandResult::success("license server: " +
                                                                core::licenseServerUrl(context.secrets));
                             }
                             const core::Status stored =
                                 core::setLicenseServerUrl(context.secrets, args[1]);
                             if (!stored.isOk()) {
                                 return CommandResult::failure(stored.error());
                             }
                             return CommandResult::success("license server is " + args[1]);
                         }

                         return CommandResult::failure(
                             core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                         "unknown license action: " + action));
                     }});

    LUM_DEBUG(kSubsystem, "registered %zu built in commands", commands().size());
}

} // namespace zephyr::commands
