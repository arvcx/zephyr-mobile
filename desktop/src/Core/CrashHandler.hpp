#pragma once

// Last-resort crash reporting.
//
// The rule this file exists to protect: a crash is never normal control flow.
// Everything that can fail returns a Status. This handler is the safety net for
// the cases that should not happen -- a genuine bug, a stack overflow, a bad
// allocation from a third party.
//
// Two layers:
//
//   * std::set_terminate catches an escaping C++ exception, which is a normal
//     place to run C++ code and to format a message.
//   * On Windows, an unhandled-exception filter (SetUnhandledExceptionFilter),
//     which is where an access violation and other SEH faults arrive. It
//     captures a stack trace via StackWalk64, writes a minidump via
//     MiniDumpWriteDump, and produces a plain-text report with the exception
//     code, faulting address, register state, stack frames with symbols (when
//     a PDB is available), and a module list. It then returns
//     EXCEPTION_CONTINUE_SEARCH so the platform's own reporting (Windows Error
//     Reporting, event log) still runs.
//
// The handler deliberately does not try to keep running, unwind, or repair
// state. After an access violation the process has no guarantees left, and
// pretending otherwise is how a small bug becomes a corrupted install.

#include <functional>
#include <string>

namespace zephyr::core {

class CrashHandler {
public:
    /// Installs the terminate hook and the Windows unhandled-exception filter.
    /// Safe to call once per process; later calls are ignored.
    ///
    /// \param reportDirectory directory the crash report and minidump are
    ///        written to. Must already exist, and must be writable by the user.
    static void install(std::string reportDirectory);

    /// A last-resort hook run at the start of the crash path, before the report
    /// is written. Its one job is telling the game servers the sessions are
    /// closing, so bots do not stay "online" until the server's own timeout
    /// expires. It must not throw, block or allocate; a throw from it is
    /// swallowed because a second fault would cost the report too.
    static void setEmergencyShutdown(std::function<void()> hook);

    /// Restores the default dispositions. Used by tests, and by the report
    /// writer so it does not re-enter itself.
    static void uninstall();

    /// Path the crash report is written to, or an empty string when no
    /// directory was configured. The file only exists after a crash.
    [[nodiscard]] static std::string lastReportPath();

    /// Path the minidump is written to, or an empty string when no directory
    /// was configured or minidump generation failed. The file only exists after
    /// a crash.
    [[nodiscard]] static std::string lastMinidumpPath();
};

} // namespace zephyr::core
