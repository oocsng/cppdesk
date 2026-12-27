// Deskpal safety: fixes from the big check before 1.2.1. Uses the desks and fakes of the files before it.

namespace {

std::string safetyFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}

long long safetyMs(const std::function<void()>& work) {
    const auto from = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

// A1: build.ps1 builds the Windows release, CMakeLists.txt everything else
void testSafetyBuildList() {
#if defined(CPPDESK_SOURCE_DIR)
    const std::filesystem::path root = CPPDESK_SOURCE_DIR;
    const std::string cmake = safetyFile(root / "CMakeLists.txt"), ps = safetyFile(root / "build.ps1");
    size_t listed = 0;
    const auto block = [&](size_t at) {   // the sources from there to the closing bracket
        const size_t end = cmake.find(')', at);
        for (size_t from = cmake.find("src/", at); from < end; from = cmake.find("src/", from + 1)) {
            const std::string name = cmake.substr(from, cmake.find_first_of(" \r\n)", from) - from);
            const bool there = ps.find("\"" + name + "\"") != std::string::npos;
            if (!there) std::cerr << "  got: build.ps1 does not build " << name << "\n";
            TEST_ASSERT(there);
            ++listed;
        }
    };
    block(cmake.find("set(CORE_SOURCES"));
    const size_t windows = cmake.find("if(WIN32)"), others = cmake.find("find_library(LIB_ZSTD", windows);
    for (size_t at = cmake.find("list(APPEND CORE_SOURCES", windows); at < others; at = cmake.find("list(APPEND CORE_SOURCES", at + 1)) block(at);
    TEST_ASSERT(listed > 70);
#endif
}

}   // namespace

void testDeskpalSafety() {
    testSafetyBuildList();
}
