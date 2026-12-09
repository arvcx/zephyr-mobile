#include "Core/CrashHandler.hpp"

#pragma comment(lib, "dbghelp.lib")

#include <atomic>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>

#include "Core/Logger.hpp"
#include "Core/Version.hpp"

#include <Windows.h>
#include <dbghelp.h>
#include <TlHelp32.h>

namespace zephyr::core {

namespace {

constexpr const char* kSubsystem = "core.crash";
constexpr int kMaxFrames = 64;
constexpr size_t kPathLimit = 512;

std::atomic<bool> g_installed{false};
std::atomic_flag g_reporting = ATOMIC_FLAG_INIT;
std::string g_directory;
std::string g_reportPath;
std::string g_minidumpPath;
HANDLE g_symProcess = nullptr;
std::function<void()> g_emergencyShutdown;

/// Runs the process-level hook (the bot disconnect) from the crash path. The
/// hook is set once at startup; a throw from it is swallowed, because a second
/// fault inside a crash handler would cost the report as well.
void runEmergencyShutdown() {
    if (!g_emergencyShutdown) {
        return;
    }
    try {
        g_emergencyShutdown();
    } catch (...) {
    }
}

const char* exceptionCodeName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:         return "ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:    return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_BREAKPOINT:               return "BREAKPOINT";
    case EXCEPTION_DATATYPE_MISALIGNMENT:    return "DATATYPE_MISALIGNMENT";
    case EXCEPTION_FLT_DENORMAL_OPERAND:     return "FLT_DENORMAL_OPERAND";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:       return "FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INEXACT_RESULT:       return "FLT_INEXACT_RESULT";
    case EXCEPTION_FLT_INVALID_OPERATION:    return "FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW:             return "FLT_OVERFLOW";
    case EXCEPTION_FLT_STACK_CHECK:          return "FLT_STACK_CHECK";
    case EXCEPTION_FLT_UNDERFLOW:            return "FLT_UNDERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION:      return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:            return "IN_PAGE_ERROR";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:       return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW:             return "INT_OVERFLOW";
    case EXCEPTION_INVALID_DISPOSITION:      return "INVALID_DISPOSITION";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "NONCONTINUABLE_EXCEPTION";
    case EXCEPTION_PRIV_INSTRUCTION:         return "PRIV_INSTRUCTION";
    case EXCEPTION_SINGLE_STEP:              return "SINGLE_STEP";
    case EXCEPTION_STACK_OVERFLOW:           return "STACK_OVERFLOW";
    case EXCEPTION_GUARD_PAGE:               return "GUARD_PAGE";
    case EXCEPTION_INVALID_HANDLE:           return "INVALID_HANDLE";
    default:                                 return "UNKNOWN";
    }
}




void appendRegisters(FILE* file, const CONTEXT* ctx) {
    std::fprintf(file, "\nregisters:\n");
#if defined(_M_X64)
    std::fprintf(file, "  rip=0x%016llX  rsp=0x%016llX  rbp=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rip),
                 static_cast<unsigned long long>(ctx->Rsp),
                 static_cast<unsigned long long>(ctx->Rbp));
    std::fprintf(file, "  rax=0x%016llX  rbx=0x%016llX  rcx=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rax),
                 static_cast<unsigned long long>(ctx->Rbx),
                 static_cast<unsigned long long>(ctx->Rcx));
    std::fprintf(file, "  rdx=0x%016llX  rsi=0x%016llX  rdi=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rdx),
                 static_cast<unsigned long long>(ctx->Rsi),
                 static_cast<unsigned long long>(ctx->Rdi));
    std::fprintf(file, "  r8 =0x%016llX  r9 =0x%016llX  r10=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->R8),
                 static_cast<unsigned long long>(ctx->R9),
                 static_cast<unsigned long long>(ctx->R10));
    std::fprintf(file, "  r11=0x%016llX  r12=0x%016llX  r13=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->R11),
                 static_cast<unsigned long long>(ctx->R12),
                 static_cast<unsigned long long>(ctx->R13));
    std::fprintf(file, "  r14=0x%016llX  r15=0x%016llX\n",
                 static_cast<unsigned long long>(ctx->R14),
                 static_cast<unsigned long long>(ctx->R15));
    std::fprintf(file, "  eflags=0x%08lX  cs=0x%04X  ss=0x%04X\n",
                 static_cast<unsigned long>(ctx->EFlags),
                 static_cast<unsigned>(ctx->SegCs),
                 static_cast<unsigned>(ctx->SegSs));
#elif defined(_M_IX86)
    std::fprintf(file, "  eip=0x%08lX  esp=0x%08lX  ebp=0x%08lX\n",
                 static_cast<unsigned long>(ctx->Eip),
                 static_cast<unsigned long>(ctx->Esp),
                 static_cast<unsigned long>(ctx->Ebp));
    std::fprintf(file, "  eax=0x%08lX  ebx=0x%08lX  ecx=0x%08lX  edx=0x%08lX\n",
                 static_cast<unsigned long>(ctx->Eax),
                 static_cast<unsigned long>(ctx->Ebx),
                 static_cast<unsigned long>(ctx->Ecx),
                 static_cast<unsigned long>(ctx->Edx));
    std::fprintf(file, "  esi=0x%08lX  edi=0x%08lX  eflags=0x%08lX\n",
                 static_cast<unsigned long>(ctx->Esi),
                 static_cast<unsigned long>(ctx->Edi),
                 static_cast<unsigned long>(ctx->EFlags));
#endif
}

void captureStackTrace(FILE* reportFile, const CONTEXT* ctx) {
    std::fprintf(reportFile, "\nstack:\n");

    STACKFRAME64 frame{};
    DWORD machineType = 0;

#if defined(_M_X64)
    machineType = IMAGE_FILE_MACHINE_AMD64;
    frame.AddrPC.Offset = ctx->Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx->Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx->Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
#elif defined(_M_IX86)
    machineType = IMAGE_FILE_MACHINE_I386;
    frame.AddrPC.Offset = ctx->Eip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx->Ebp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx->Esp;
    frame.AddrStack.Mode = AddrModeFlat;
#else
    std::fprintf(reportFile, "  (unsupported architecture)\n");
    return;
#endif

    const HANDLE process = g_symProcess != nullptr ? g_symProcess : ::GetCurrentProcess();
    const HANDLE thread = ::GetCurrentThread();

    alignas(SYMBOL_INFO) char symbolBuffer[sizeof(SYMBOL_INFO) + 256] = {};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(symbolBuffer);
    sym->MaxNameLen = 255;
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);

    IMAGEHLP_LINE64 lineInfo{};
    lineInfo.SizeOfStruct = sizeof(lineInfo);

    CONTEXT walkCtx = *ctx;

    for (int i = 0; i < kMaxFrames; ++i) {
        const BOOL walked = ::StackWalk64(
            machineType, process, thread, &frame, &walkCtx,
            nullptr,
            ::SymFunctionTableAccess64,
            ::SymGetModuleBase64,
            nullptr);

        if (!walked || frame.AddrPC.Offset == 0) {
            break;
        }

        const DWORD64 pc = frame.AddrPC.Offset;

        char moduleName[kPathLimit] = "<unknown>";
        const DWORD64 modBase = ::SymGetModuleBase64(process, pc);
        if (modBase != 0) {
            IMAGEHLP_MODULE64 modInfo{};
            modInfo.SizeOfStruct = sizeof(modInfo);
            if (::SymGetModuleInfo64(process, pc, &modInfo)) {
                std::snprintf(moduleName, sizeof(moduleName), "%s", modInfo.ModuleName);
            }
        }

        bool hasSymbol = false;
        char symbolName[256] = {};
        DWORD64 displacement64 = 0;
        if (::SymFromAddr(process, pc, &displacement64, sym)) {
            std::snprintf(symbolName, sizeof(symbolName), "%s+0x%llX",
                          sym->Name, static_cast<unsigned long long>(displacement64));
            hasSymbol = true;
        }

        bool hasFile = false;
        char fileName[256] = {};
        int fileLine = 0;
        DWORD displacement32 = 0;
        if (::SymGetLineFromAddr64(process, pc, &displacement32, &lineInfo)) {
            std::snprintf(fileName, sizeof(fileName), "%s", lineInfo.FileName);
            fileLine = static_cast<int>(lineInfo.LineNumber);
            hasFile = true;
        }

        if (hasSymbol && hasFile) {
            std::fprintf(reportFile, "  #%d  0x%016llX  %s!%s  (%s:%d)\n",
                         i, static_cast<unsigned long long>(pc),
                         moduleName, symbolName, fileName, fileLine);
        } else if (hasSymbol) {
            std::fprintf(reportFile, "  #%d  0x%016llX  %s!%s\n",
                         i, static_cast<unsigned long long>(pc),
                         moduleName, symbolName);
        } else {
            std::fprintf(reportFile, "  #%d  0x%016llX  %s\n",
                         i, static_cast<unsigned long long>(pc), moduleName);
        }
    }
}

void writeModuleList(FILE* reportFile) {
    std::fprintf(reportFile, "\nmodules:\n");

    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, ::GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) {
        std::fprintf(reportFile, "  (unable to enumerate)\n");
        return;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    int count = 0;
    if (::Module32FirstW(snapshot, &entry)) {
        do {
            char name[256] = {};
            ::WideCharToMultiByte(CP_UTF8, 0, entry.szModule, -1,
                                  name, sizeof(name), nullptr, nullptr);
            std::fprintf(reportFile, "  0x%p  %s  (size 0x%lX)\n",
                         entry.modBaseAddr, name,
                         static_cast<unsigned long>(entry.modBaseSize));
            ++count;
        } while (::Module32NextW(snapshot, &entry) && count < 128);
    }

    ::CloseHandle(snapshot);

    if (count == 0) {
        std::fprintf(reportFile, "  (none enumerated)\n");
    }
}

bool writeMinidump(const char* path, EXCEPTION_POINTERS* info) {
    const HANDLE file = ::CreateFileA(path, GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = ::GetCurrentThreadId();
    mei.ExceptionPointers = info;
    mei.ClientPointers = FALSE;

    const BOOL ok = ::MiniDumpWriteDump(
        ::GetCurrentProcess(), ::GetCurrentProcessId(), file,
        static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs
                                   | MiniDumpWithHandleData
                                   | MiniDumpWithUnloadedModules
                                   | MiniDumpWithIndirectlyReferencedMemory),
        info ? &mei : nullptr,
        nullptr,
        nullptr);

    ::CloseHandle(file);
    return ok != FALSE;
}

void initSymbols() {
    const HANDLE process = ::GetCurrentProcess();
    ::SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    if (::SymInitialize(process, nullptr, TRUE)) {
        g_symProcess = process;
    }
}

void cleanupSymbols() {
    if (g_symProcess != nullptr) {
        ::SymCleanup(g_symProcess);
        g_symProcess = nullptr;
    }
}

/// The Windows fault path. There is no signal() equivalent that covers an access
/// violation, so the report is written from an unhandled-exception filter, which
/// still runs C++-free formatted I/O: the process is not unwinding yet, but it
/// has no guarantees left either, so nothing here allocates, logs or throws.
///
/// The address is reported twice: absolute, and relative to the module base. The
/// relative form is what llvm-symbolizer wants for a Debug PDB, and it survives
/// the loader relocating the image.
LONG WINAPI handleUnhandledException(EXCEPTION_POINTERS* info) {
    if (g_reporting.test_and_set()) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Before anything slow: tell the game servers this process is going away so
    // the sessions are dropped now, not when the server's own timeout expires.
    runEmergencyShutdown();

    const EXCEPTION_RECORD* record = info != nullptr ? info->ExceptionRecord : nullptr;
    const CONTEXT* ctx = info != nullptr ? info->ContextRecord : nullptr;

    char reportPath[kPathLimit];
    const int reportLen = std::snprintf(
        reportPath, sizeof(reportPath), "%s\\zephyr-crash-%d.txt",
        g_directory.empty() ? "." : g_directory.c_str(),
        static_cast<int>(::GetCurrentProcessId()));

    if (reportLen <= 0 || static_cast<size_t>(reportLen) >= sizeof(reportPath)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    FILE* file = std::fopen(reportPath, "wb");
    if (file == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    std::time_t now = std::time(nullptr);
    char timeBuf[64];
    std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S UTC", std::gmtime(&now));

    std::fprintf(file, "%s fatal exception\n", ZEPHYR_DISPLAY_NAME);
    std::fprintf(file, "version %s\n", ZEPHYR_VERSION_STRING);
    std::fprintf(file, "time %s\n", timeBuf);
    std::fprintf(file, "pid %d\n", static_cast<int>(::GetCurrentProcessId()));

    if (record != nullptr) {
        const auto address = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
        const auto base = reinterpret_cast<uintptr_t>(::GetModuleHandleW(nullptr));

        std::fprintf(file, "\nexception:\n");
        std::fprintf(file, "  code 0x%08lX (%s)\n",
                     static_cast<unsigned long>(record->ExceptionCode),
                     exceptionCodeName(record->ExceptionCode));
        std::fprintf(file, "  address 0x%llX (module +0x%llX)\n",
                     static_cast<unsigned long long>(address),
                     static_cast<unsigned long long>(address - base));
        std::fprintf(file, "  flags 0x%08lX\n",
                     static_cast<unsigned long>(record->ExceptionFlags));

        if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION
            && record->NumberParameters >= 2) {
            const char* accessType = record->ExceptionInformation[0] == 0
                ? "read" : record->ExceptionInformation[0] == 1
                ? "write" : "execute";
            std::fprintf(file, "  type %s at 0x%llX\n",
                         accessType,
                         static_cast<unsigned long long>(record->ExceptionInformation[1]));
        }
    }

    if (ctx != nullptr) {
        appendRegisters(file, ctx);
        captureStackTrace(file, ctx);
    }

    writeModuleList(file);

    std::fclose(file);
    g_reportPath = reportPath;

    char dumpPath[kPathLimit];
    const int dumpLen = std::snprintf(
        dumpPath, sizeof(dumpPath), "%s\\zephyr-crash-%d.dmp",
        g_directory.empty() ? "." : g_directory.c_str(),
        static_cast<int>(::GetCurrentProcessId()));
    if (dumpLen > 0 && static_cast<size_t>(dumpLen) < sizeof(dumpPath)) {
        if (writeMinidump(dumpPath, info)) {
            g_minidumpPath = dumpPath;
        }
    }

    // Let the platform's own reporting run as well: it is what produces the
    // crash entry in the Windows event log and any local dump.
    return EXCEPTION_CONTINUE_SEARCH;
}

void handleTerminate() {
    // An escaping exception means a bug: report it in full, because the process
    // is about to die and this is the last chance to say why.
    runEmergencyShutdown();
    std::string what = "unknown";
    try {
        std::rethrow_exception(std::current_exception());
    } catch (const std::exception& error) {
        what = error.what();
    } catch (...) {
        what = "non-standard exception";
    }
    LUM_FATAL(kSubsystem, "terminating: %s", what.c_str());
    // Logger::flush() is void; if the file sink fails the report on disk is
    // already gone, so fall back to stderr rather than exiting silently.
    Logger::instance().flush();
    static_cast<void>(std::fputs("zephyr: terminating after an unhandled exception\n",
                                 stderr));
    std::abort();
}

} // namespace

void CrashHandler::install(std::string reportDirectory) {
    if (g_installed.exchange(true)) {
        return;
    }
    g_directory = std::move(reportDirectory);

    initSymbols();
    std::set_terminate(&handleTerminate);
    ::SetUnhandledExceptionFilter(&handleUnhandledException);
}

void CrashHandler::setEmergencyShutdown(std::function<void()> hook) {
    g_emergencyShutdown = std::move(hook);
}

void CrashHandler::uninstall() {
    std::set_terminate(nullptr);
    ::SetUnhandledExceptionFilter(nullptr);
    cleanupSymbols();
    g_installed = false;
    g_reportPath.clear();
    g_minidumpPath.clear();
    g_directory.clear();
    g_emergencyShutdown = nullptr;
}

std::string CrashHandler::lastReportPath() {
    return g_reportPath;
}

std::string CrashHandler::lastMinidumpPath() {
    return g_minidumpPath;
}

} // namespace zephyr::core
