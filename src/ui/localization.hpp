#pragma once

#include <string>
#include <string_view>

#include "ui/settings.hpp"

namespace nexus::ui {
struct Translation {
  std::string_view english;
  std::string_view chinese;
};

[[nodiscard]] std::string Localize(Language language, std::string_view text);
[[nodiscard]] std::string LocalizedLabel(Language language, std::string_view label);
}  // namespace nexus::ui
