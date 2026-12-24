// The name Windows shows on notifications.

// Windows shows the exe's FileDescription as the sender of its notifications, so it is the name alone.
void testNotificationName() {
    std::cout << "[TEST] The exe is described as just CppDesk..." << std::endl;
#if defined(CPPDESK_SOURCE_DIR)
    const std::filesystem::path src = std::filesystem::path(CPPDESK_SOURCE_DIR) / "src";
#else
    const std::filesystem::path src = "src";
#endif
    auto between = [&](const char* name, const std::string& open, const std::string& close) {
        std::ifstream in(src / name, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const size_t at = text.find(open);
        const size_t from = at == std::string::npos ? text.size() : at + open.size();
        return text.substr(from, text.find(close, from) - from);
    };
    TEST_ASSERT(between("cppdesk.rc", "\"FileDescription\", \"", "\"") == "CppDesk");
    TEST_ASSERT(between("cppdesk.manifest", "<description>", "</description>") == "CppDesk");
}
