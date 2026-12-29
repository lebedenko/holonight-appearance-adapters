#include "gtk_palette_common.h"

#include <format>
#include <iterator>

namespace Holonight::Adapters::GtkPalette {

std::string definitions(const Snapshot& snapshot) {
  std::string css;
  css.reserve(kColorRoleNames.size() * 80);
  for (std::size_t index = 0; index < kColorRoleNames.size(); ++index) {
    const auto color = snapshot.colors.at(index);
    std::format_to(std::back_inserter(css), "@define-color holonight_{} rgba({}, {}, {}, {:.6f});\n",
                   kColorRoleNames.at(index), color.red, color.green, color.blue,
                   static_cast<double>(color.alpha) / 255.0);
  }
  return css;
}

}  // namespace Holonight::Adapters::GtkPalette
