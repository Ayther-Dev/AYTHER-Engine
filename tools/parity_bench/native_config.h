// The session configuration of the native megadrive machine in Tessera's wire
// format (spec 008, TP-209.1; spec 009, RF-6.2), delegated to
// engine::NativeEmulation::build_config.
#pragma once

#include <ayther/engine/native_emulation.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace ayther::parity {

/// The megadrive configuration for `content` (a ROM image) with `memory` as
/// the initial persistent memory; nullopt when the installed Tessera has no
/// matching backend (or the Engine was built without Tessera).
inline std::optional<engine::NativeConfig>
megadrive_native_config(std::vector<std::uint8_t> content,
                        std::vector<std::uint8_t> memory,
                        std::string_view rom_path_hint = {}) {
  std::vector<engine::NativeBackendInfo> backends;
  if (engine::NativeEmulation::backends(backends).code != 0)
    return std::nullopt;
  engine::NativeDetection det;
  std::string_view wanted_id = "megadrive";
  std::uint32_t wanted_sys = 1;
  if (engine::NativeEmulation::detect(content, 0, det).code == 0 &&
      det.system != 0) {
    wanted_sys = det.system;
  } else {
    auto ends_with_ci = [](std::string_view s, std::string_view ext) {
      if (s.size() < ext.size())
        return false;
      const auto tail = s.substr(s.size() - ext.size());
      for (std::size_t i = 0; i < ext.size(); ++i) {
        const char a = tail[i];
        const char b = ext[i];
        if ((a >= 'A' && a <= 'Z' ? a + 32 : a) != b)
          return false;
      }
      return true;
    };
    if (ends_with_ci(rom_path_hint, ".sms"))
      wanted_sys = 2;
    else if (ends_with_ci(rom_path_hint, ".gg"))
      wanted_sys = 3;
    else if (ends_with_ci(rom_path_hint, ".sg"))
      wanted_sys = 4;
  }
  if (wanted_sys == 2)
    wanted_id = "mastersystem";
  else if (wanted_sys == 3)
    wanted_id = "gamegear";
  else if (wanted_sys == 4)
    wanted_id = "sg1000";
  const auto found =
      std::ranges::find(backends, wanted_id, &engine::NativeBackendInfo::id);
  if (found == backends.end())
    return std::nullopt;
  engine::NativeConfig result;
  result.backend_id = found->id;
  result.content = std::move(content);
  result.initial_persistent_memory = std::move(memory);
  result.system_override = wanted_sys;
  if (engine::NativeEmulation::build_config(
          result.backend_id, result.initial_persistent_memory, result.config)
          .code != 0) {
    return std::nullopt;
  }
  return result;
}

} // namespace ayther::parity
