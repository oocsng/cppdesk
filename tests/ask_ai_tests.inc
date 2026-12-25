// Ask AI: what must never leave this PC by way of the clipboard, a log or an error text. Every key here is made up.

namespace {

void testAskAi_KeyShapes() {
    const std::string claude = "sk-ant-api03-TEST_abcdef-0123456789", openAi = "sk-proj-TESTabcdef0123456789";
    const std::string a35(35, 'a'), a40(40, 'b');
    for (const std::string& key : { claude, openAi, std::string("sk-svcacct-TEST0123456789"), "sk-" + std::string(32, 'T'),
                                    "AIza" + a35, "xai-" + a40, "ghp_" + std::string(36, 'c'), "github_pat_" + a40 }) {
        TEST_ASSERT(looksLikeApiKey(key));
        TEST_ASSERT(withoutKeys(key) == "[key removed]");
        for (const auto& [before, after] : { std::pair<std::string, std::string>{ "  ", "\r\n" }, { "OPENAI_API_KEY=", "" },
                                             { "{\"key\": \"", "\"}" }, { "Bearer ", ", then" }, { "use ", ". Then go on" },
                                             { "caf\xC3\xA9", "\xE2\x80\xA6" }, { "?key=", "&x=1" } }) {
            TEST_ASSERT(looksLikeApiKey(before + key + after));
            TEST_ASSERT(withoutKeys(before + key + after) == before + "[key removed]" + after);
        }
    }
    TEST_ASSERT(withoutKeys(claude + " and " + openAi) == "[key removed] and [key removed]");

    for (const std::string& plain : { std::string(), std::string("sk-"), std::string("sk-ant-"), std::string("sk-proj-notes"),
                                      "task-" + a40, "disk-" + a40, "my_sk-" + a40,
                                      std::string("sk-550e8400-e29b-41d4-a716-446655440000"),
                                      std::string("sk-learn-tutorial-for-beginners-part-two-2026"),
                                      std::string("sk-ant-farm-holiday-photos-2026"), "sk-" + a40 + ".png",
                                      "C:\\pictures\\sk-" + a40 + ".jpeg", "sk-" + std::string(31, 'a'),
                                      "AIza" + a35.substr(1), "xai-" + a40.substr(1), std::string("ghp_short"),
                                      std::string("https://example.com/sk-news/2026") }) {
        TEST_ASSERT(!looksLikeApiKey(plain));
        TEST_ASSERT(withoutKeys(plain) == plain);
    }
}

} // namespace

void testAskAi() {
    std::cout << "[TEST ASK AI] Keys and the clipboard..." << std::endl;
    testAskAi_KeyShapes();
}
