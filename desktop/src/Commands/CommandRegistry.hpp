#pragma once

// Command registry for the console and the command palette.
//
// Commands are the only way the UI can trigger engine work, and each one routes
// through a manager, so business logic never leaks into widgets.

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Core/AppContext.hpp"
#include "Core/Error.hpp"

namespace zephyr::commands {

struct CommandResult {
    bool ok = true;
    std::string output;
    core::Error error;

    static CommandResult success(std::string text);
    static CommandResult failure(core::Error error);
};

class CommandRegistry {
public:
    using Handler = std::function<CommandResult(core::AppContext&, const std::vector<std::string>&)>;

    struct Command {
        std::string name;
        std::string usage;
        std::string description;
        std::string category;
        Handler handler;
    };

    explicit CommandRegistry(core::AppContext* context) : context_(context) {}

    void registerCommand(Command command);
    [[nodiscard]] bool has(const std::string& name) const;
    [[nodiscard]] std::vector<Command> commands() const;
    [[nodiscard]] std::vector<std::string> names() const;
    /// Prefix match search used by the palette.
    [[nodiscard]] std::vector<std::string> search(std::string_view prefix) const;

    CommandResult execute(std::string_view line) const;
    CommandResult execute(const std::string& name, const std::vector<std::string>& args) const;

    /// Registers the built in command set.
    void registerBuiltins();

private:
    core::AppContext* context_ = nullptr;
    mutable std::mutex mutex_;
    std::map<std::string, Command> commands_;
};

} // namespace zephyr::commands
