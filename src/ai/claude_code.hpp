#pragma once

// "Run AI assistant on this PC": the person's own Claude Code answers, with its own sign-in. CppDesk starts the program they
// installed, without any tool and in an empty folder, for one question at a time. It never looks for its login.

#include "maker_api.hpp"

#include <atomic>

namespace cppdesk::ai::detail {

const std::vector<AiModel>& claudeCodeModels();   // the names Claude Code itself has for the newest of each line, the default first

// What to say when the usual words for a fault are about keys; empty: they are not
std::string claudeCodeText(AiFail fail, const std::string& code);

inline constexpr const char* kClaudeCodeNotAsAdmin = "CppDesk runs as administrator. Start it normally to use Claude Code.";   // what it starts would have the same rights

struct ClaudeCodeRun {
    HttpResult http;               // as if it had come over the network, for AnswerReader
    AiFail fail = AiFail::None;    // what stopped it before the question was given to it, with its words in say
    std::string say;
    std::string who;               // whose account it uses; empty when it did not say
    std::string version;
    bool otherVersion = false;     // not the one that was checked, so nothing was given to it
    bool credits = false;          // the plan's limit is near, and questions go on after it for money
};

// One start of the program. seen: the account last known, if any; checked: the version that passed the check.
// Without them it is the check itself, so ask must not hold anything of the person. onBody gets lines for AnswerReader.
struct ClaudeCodeSeen {
    std::string who, checked;
    bool tellCredits = false;   // that it goes on for money now: stop so the person hears it first
};
ClaudeCodeRun runClaudeCode(const ClaudeCodeSetup& setup, const std::filesystem::path& folder, const AiAsk& ask, const std::string& model,
                            Effort effort, const ClaudeCodeSeen* seen, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop);

struct ClaudeCodePlanUsage {
    std::optional<AiPlanUsage> usage;
    std::string who;
};
// Fixed "/usage" start: takes no AiAsk, so nothing of the person, the talk or the other computer can enter it.
ClaudeCodePlanUsage runClaudeCodePlanUsage(const ClaudeCodeSetup& setup, const std::filesystem::path& folder,
                                           const ClaudeCodeSeen& seen, const std::atomic<bool>& stop);

#if defined(CPPDESK_TESTS)
extern std::atomic<int> claudeCodeSleptForTest;   // seconds that this PC slept, taken once
extern std::atomic<int> claudeCodeStartSecondsForTest;
extern std::atomic<int64_t> planUsageClockAdvanceForTest;   // seconds added to the monotonic clock for plan usage timers
#endif

} // namespace cppdesk::ai::detail
