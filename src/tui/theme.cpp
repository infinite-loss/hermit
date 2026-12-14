#include "tui/theme.hpp"

namespace hermit::tui {

namespace {

Theme make(const char* name, std::uint32_t bg, std::uint32_t panel, std::uint32_t element, std::uint32_t border,
           std::uint32_t borderActive, std::uint32_t text, std::uint32_t muted, std::uint32_t primary, std::uint32_t secondary,
           std::uint32_t accent, std::uint32_t error, std::uint32_t warning, std::uint32_t success, std::uint32_t info,
           std::uint32_t addBg, std::uint32_t delBg) {
  Theme t;
  t.name = name;
  t.background = Color::hex(bg);
  t.panel = Color::hex(panel);
  t.element = Color::hex(element);
  t.border = Color::hex(border);
  t.borderActive = Color::hex(borderActive);
  t.text = Color::hex(text);
  t.textMuted = Color::hex(muted);
  t.primary = Color::hex(primary);
  t.secondary = Color::hex(secondary);
  t.accent = Color::hex(accent);
  t.error = Color::hex(error);
  t.warning = Color::hex(warning);
  t.success = Color::hex(success);
  t.info = Color::hex(info);
  t.diffAdded = t.success;
  t.diffRemoved = t.error;
  t.diffAddedBg = Color::hex(addBg);
  t.diffRemovedBg = Color::hex(delBg);
  return t;
}

}  // namespace

Color Theme::agentColor(std::size_t index) const {
  const Color colors[] = {secondary, accent, success, warning, info, primary};
  return colors[index % (sizeof colors / sizeof colors[0])];
}

const std::vector<Theme>& ThemeRegistry::all() {
  static const std::vector<Theme> themes = {
      //    name          bg        panel     element   border    active    text      muted     primary   secondary accent    error     warning   success   info      addBg     delBg
      make("hermit",      0x0b0c0e, 0x15171a, 0x1f2227, 0x3a3f47, 0x5c6470, 0xe6e6e6, 0x7d8590, 0xf2a65a, 0x5c9cf5, 0xb48ead, 0xe06c75, 0xe5c07b, 0x7fd88f, 0x56b6c2, 0x16291d, 0x2e1a1d),
      make("tokyonight",  0x1a1b26, 0x1f2335, 0x292e42, 0x3b4261, 0x565f89, 0xc0caf5, 0x737aa2, 0x7aa2f7, 0xbb9af7, 0xff9e64, 0xf7768e, 0xe0af68, 0x9ece6a, 0x7dcfff, 0x20303b, 0x37222c),
      make("gruvbox",     0x282828, 0x32302f, 0x3c3836, 0x504945, 0x7c6f64, 0xebdbb2, 0x928374, 0xfabd2f, 0x83a598, 0xd3869b, 0xfb4934, 0xfe8019, 0xb8bb26, 0x8ec07c, 0x32361a, 0x3c1f1e),
      make("catppuccin",  0x1e1e2e, 0x181825, 0x313244, 0x45475a, 0x6c7086, 0xcdd6f4, 0x7f849c, 0xcba6f7, 0x89b4fa, 0xf5c2e7, 0xf38ba8, 0xf9e2af, 0xa6e3a1, 0x94e2d5, 0x25352c, 0x3a2433),
      make("nord",        0x2e3440, 0x3b4252, 0x434c5e, 0x4c566a, 0x616e88, 0xeceff4, 0x8a93a6, 0x88c0d0, 0x81a1c1, 0xb48ead, 0xbf616a, 0xebcb8b, 0xa3be8c, 0x8fbcbb, 0x3a4a41, 0x4a3a40),
      make("paper",       0xfafafa, 0xf0f0f0, 0xe4e4e4, 0xc8c8c8, 0x9a9a9a, 0x24292f, 0x6e7781, 0xb35900, 0x0969da, 0x8250df, 0xcf222e, 0x9a6700, 0x1a7f37, 0x1b7c83, 0xdafbe1, 0xffebe9),
  };
  return themes;
}

const Theme& ThemeRegistry::find(std::string_view name) {
  for (const auto& t : all())
    if (t.name == name) return t;
  return all().front();
}

}  // namespace hermit::tui
