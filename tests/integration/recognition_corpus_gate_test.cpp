#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {

bool has_non_empty_env(const char *name) {
#ifdef _WIN32
    char *raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || raw == nullptr) {
        return false;
    }
    const std::unique_ptr<char, decltype(&std::free)> guard(raw, &std::free);
    return raw[0] != '\0';
#else
    const char *value = std::getenv(name);
    return value != nullptr && value[0] != '\0';
#endif
}

} // namespace

int main() {
    if (!has_non_empty_env("AYTHER_CORPUS_ROM") ||
        !has_non_empty_env("AYTHER_CORPUS_PROJECT") ||
        !has_non_empty_env("AYTHER_CORPUS_TAKE")) {
        std::printf("Skipped: set AYTHER_CORPUS_ROM, AYTHER_CORPUS_PROJECT, and "
                    "AYTHER_CORPUS_TAKE to run recognition-corpus checks.\n");
        return 77;
    }

    std::printf("Corpus environment variables present.\n");
    return 0;
}
