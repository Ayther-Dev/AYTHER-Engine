#include <audio_fixture/golden_axe_rule_loader.hpp>

#include <string>

int main() {
  const std::string path =
      std::string(AYTHER_TEST_DATA_DIR) + "/golden_axe_rules_1_3.txt";
  return ayther::test::audio_fixture::verify_golden_axe_rule_cases(path, false)
             ? 0
             : 1;
}
