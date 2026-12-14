#include "tui/dialogs.hpp"

#include <algorithm>

#include "core/util.hpp"
#include "tui/text.hpp"

namespace hermit::tui {

namespace {

struct Box {
  int x, y, w, h;
};

// Draws the dialog frame (panel background, title, "esc" hint) and returns it.
Box drawFrame(Screen& screen, const Theme& theme, int wantW, int wantH, const std::string& title) {
  Box b;
  b.w = std::clamp(wantW, 20, std::max(20, screen.width() - 4));
  b.h = std::clamp(wantH, 5, std::max(5, screen.height() - 2));
  b.x = std::max(0, (screen.width() - b.w) / 2);
  b.y = std::max(0, (screen.height() - b.h) / 3);
  screen.fill(b.x, b.y, b.w, b.h, Style{theme.text, theme.panel});
  screen.put(b.x + 2, b.y + 1, title, fgStyle(theme.text).withBold(), b.w - 8);
  screen.put(b.x + b.w - 5, b.y + 1, "esc", fgStyle(theme.textMuted));
  return b;
}

}  // namespace

// ------------------------------------------------------------- SelectDialog

SelectDialog::SelectDialog(std::string title, std::vector<SelectItem> items, Callback onSelect)
    : title_(std::move(title)), items_(std::move(items)), onSelect_(std::move(onSelect)) {
  refilter();
}

void SelectDialog::setItems(std::vector<SelectItem> items) {
  const SelectItem* current = highlighted();
  const std::string keep = current ? current->value : std::string();
  items_ = std::move(items);
  refilter();
  if (!keep.empty()) selectValue(keep);
}

void SelectDialog::selectValue(const std::string& value) {
  for (std::size_t i = 0; i < filtered_.size(); ++i) {
    if (items_[filtered_[i]].value == value && !items_[filtered_[i]].disabled) {
      selected_ = i;
      return;
    }
  }
}

void SelectDialog::refilter() {
  filtered_.clear();
  if (filter_.empty()) {
    for (std::size_t i = 0; i < items_.size(); ++i) filtered_.push_back(i);
  } else {
    std::vector<std::pair<int, std::size_t>> scored;
    for (std::size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].disabled) continue;
      int score = std::max(fuzzyScore(filter_, items_[i].label), fuzzyScore(filter_, items_[i].category + " " + items_[i].label) - 50);
      if (score > 0) scored.emplace_back(score, i);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& s : scored) filtered_.push_back(s.second);
  }
  selected_ = 0;
  scroll_ = 0;
  // Start on the first selectable row.
  while (selected_ < filtered_.size() && items_[filtered_[selected_]].disabled) ++selected_;
  if (selected_ >= filtered_.size()) selected_ = 0;
  browse_ = std::none_of(filtered_.begin(), filtered_.end(), [&](std::size_t i) { return !items_[i].disabled; });
}

std::vector<const SelectItem*> SelectDialog::visibleItems() const {
  std::vector<const SelectItem*> out;
  for (auto i : filtered_) out.push_back(&items_[i]);
  return out;
}

const SelectItem* SelectDialog::highlighted() const {
  if (selected_ >= filtered_.size()) return nullptr;
  const SelectItem& item = items_[filtered_[selected_]];
  return item.disabled ? nullptr : &item;
}

void SelectDialog::move(int delta) {
  if (filtered_.empty()) return;
  if (browse_) {  // informational list: scroll the view (clamped when drawn)
    if (delta < 0) scroll_ = scroll_ > 0 ? scroll_ - 1 : 0;
    else ++scroll_;
    return;
  }
  const auto n = static_cast<int>(filtered_.size());
  int idx = static_cast<int>(selected_);
  for (int tries = 0; tries < n; ++tries) {
    idx = ((idx + delta) % n + n) % n;
    if (!items_[filtered_[static_cast<std::size_t>(idx)]].disabled) break;
  }
  selected_ = static_cast<std::size_t>(idx);
  if (onHighlight)
    if (const SelectItem* item = highlighted()) onHighlight(*item);
}

void SelectDialog::onKey(const KeyEvent& key) {
  switch (key.key) {
    case Key::Escape:
      close();
      if (onCancel) onCancel();
      return;
    case Key::Enter:
      if (const SelectItem* item = highlighted()) {
        const SelectItem chosen = *item;  // the callback may replace our items
        close();
        if (onSelect_) onSelect_(chosen);
      }
      return;
    case Key::Up: move(-1); return;
    case Key::Down: case Key::Tab: move(1); return;
    case Key::BackTab: move(-1); return;
    case Key::PageUp: for (int i = 0; i < 8; ++i) move(-1); return;
    case Key::PageDown: for (int i = 0; i < 8; ++i) move(1); return;
    case Key::WheelUp: move(-1); return;
    case Key::WheelDown: move(1); return;
    case Key::Backspace:
      if (!filter_.empty()) {
        std::u32string u = utf8::toU32(filter_);
        u.pop_back();
        filter_ = utf8::fromU32(u);
        refilter();
      }
      return;
    case Key::Paste:
      filter_ += str::trim(key.text.substr(0, key.text.find('\n')));
      refilter();
      return;
    case Key::Char:
      if (key.ctrl) {
        if (key.ch == U'c') {
          close();
          if (onCancel) onCancel();
        } else if (key.ch == U'n') {
          move(1);
        } else if (key.ch == U'p') {
          move(-1);
        } else if (key.ch == U'u') {
          filter_.clear();
          refilter();
        } else if (key.ch == U'd' && onDelete) {
          if (const SelectItem* item = highlighted()) {
            const SelectItem chosen = *item;
            onDelete(chosen);
          }
        }
        return;
      }
      if (key.alt || utf8::charWidth(key.ch) == 0) return;
      utf8::append(filter_, key.ch);
      refilter();
      return;
    default: return;
  }
}

void SelectDialog::render(Screen& screen, const Theme& theme) {
  // Display rows: category headers are only shown when not filtering.
  struct Row {
    bool header;
    std::size_t index;  // into filtered_
  };
  std::vector<Row> rows;
  std::string lastCategory;
  for (std::size_t i = 0; i < filtered_.size(); ++i) {
    const SelectItem& item = items_[filtered_[i]];
    if (filter_.empty() && !item.category.empty() && item.category != lastCategory) {
      rows.push_back({true, i});
      lastCategory = item.category;
    }
    rows.push_back({false, i});
  }
  const int chrome = 6 + (footer_.empty() ? 0 : 2);
  const int listMax = std::max(3, screen.height() - 4 - chrome);
  const int listH = std::clamp(static_cast<int>(rows.size()), 1, std::min(listMax, 16));
  const Box b = drawFrame(screen, theme, 64, listH + chrome, title_);

  // Filter line
  const int fx = b.x + 2, fy = b.y + 3;
  if (filter_.empty()) {
    screen.put(fx, fy, "Search", fgStyle(theme.textMuted), b.w - 4);
    screen.setCursor(fx, fy);
  } else {
    int end = screen.put(fx, fy, filter_, fgStyle(theme.text), b.w - 5);
    screen.setCursor(end, fy);
  }

  // Keep the selection visible.
  std::size_t selectedRow = 0;
  for (std::size_t r = 0; r < rows.size(); ++r)
    if (!rows[r].header && rows[r].index == selected_) selectedRow = r;
  const auto visible = static_cast<std::size_t>(listH);
  if (!browse_) {
    if (selectedRow < scroll_) scroll_ = selectedRow > 0 && rows[selectedRow - 1].header ? selectedRow - 1 : selectedRow;
    if (selectedRow >= scroll_ + visible) scroll_ = selectedRow + 1 - visible;
  }
  scroll_ = rows.size() <= visible ? 0 : std::min(scroll_, rows.size() - visible);
  if (rows.size() > visible) {  // show that there is more above / below
    if (scroll_ > 0) screen.put(b.x + b.w - 3, b.y + 5, "↑", fgStyle(theme.textMuted));
    if (scroll_ + visible < rows.size()) screen.put(b.x + b.w - 3, b.y + 4 + listH, "↓", fgStyle(theme.textMuted));
  }

  const int ly = b.y + 5;
  if (rows.empty()) screen.put(b.x + 2, ly, "No results", fgStyle(theme.textMuted), b.w - 4);
  for (std::size_t r = scroll_; r < rows.size() && r < scroll_ + visible; ++r) {
    const int y = ly + static_cast<int>(r - scroll_);
    const SelectItem& item = items_[filtered_[rows[r].index]];
    if (rows[r].header) {
      screen.put(b.x + 2, y, item.category, fgStyle(theme.accent).withBold(), b.w - 4);
      continue;
    }
    const bool active = rows[r].index == selected_ && !item.disabled;
    Style label = fgStyle(item.disabled ? theme.textMuted : theme.text);
    Style hint = fgStyle(theme.textMuted);
    if (active) {
      screen.fill(b.x + 1, y, b.w - 2, 1, Style{theme.background, theme.primary});
      label = Style{theme.background, theme.primary}.withBold();
      hint = Style{theme.background, theme.primary};
    }
    // Group headers are hidden while filtering, so show the group inline.
    const std::string& hintText = (!filter_.empty() && item.hint.empty()) ? item.category : item.hint;
    const int hintW = std::min(utf8::width(hintText), (b.w - 6) / 2);
    screen.put(b.x + 2, y, utf8::truncate(item.label, b.w - 5 - hintW), label, b.w - 4);
    if (hintW > 0) screen.put(b.x + b.w - 2 - hintW, y, utf8::truncate(hintText, hintW), hint, hintW);
  }
  if (!footer_.empty()) screen.put(b.x + 2, b.y + b.h - 2, utf8::truncate(footer_, b.w - 4), fgStyle(theme.textMuted), b.w - 4);
}

// -------------------------------------------------------------- InputDialog

InputDialog::InputDialog(std::string title, std::string description, std::string placeholder, bool masked, Callback onSubmit)
    : title_(std::move(title)),
      description_(std::move(description)),
      placeholder_(std::move(placeholder)),
      masked_(masked),
      onSubmit_(std::move(onSubmit)) {}

void InputDialog::setValue(const std::string& value) { value_ = utf8::toU32(value); }

void InputDialog::onKey(const KeyEvent& key) {
  switch (key.key) {
    case Key::Escape:
      close();
      if (onCancel) onCancel();
      return;
    case Key::Enter: {
      const std::string value = str::trim(utf8::fromU32(value_));
      close();
      if (onSubmit_) onSubmit_(value);
      return;
    }
    case Key::Backspace:
      if (!value_.empty()) value_.pop_back();
      return;
    case Key::Paste:
      for (char32_t c : utf8::toU32(key.text))
        if (utf8::charWidth(c) > 0) value_.push_back(c);
      return;
    case Key::Char:
      if (key.ctrl) {
        if (key.ch == U'u') value_.clear();
        if (key.ch == U'c') {
          close();
          if (onCancel) onCancel();
        }
        return;
      }
      if (!key.alt && utf8::charWidth(key.ch) > 0 && value_.size() < 4096) value_.push_back(key.ch);
      return;
    default: return;
  }
}

void InputDialog::render(Screen& screen, const Theme& theme) {
  const int innerW = std::min(60, screen.width() - 8);
  auto desc = description_.empty() ? std::vector<Line>{} : wrapText(description_, fgStyle(theme.textMuted), innerW);
  const Box b = drawFrame(screen, theme, 64, 7 + static_cast<int>(desc.size()) + (desc.empty() ? 0 : 1), title_);
  int y = b.y + 3;
  for (const auto& line : desc) screen.putLine(b.x + 2, y++, b.w - 4, line);
  if (!desc.empty()) ++y;
  screen.fill(b.x + 2, y, b.w - 4, 1, Style{theme.text, theme.element});
  const int fieldW = b.w - 6;
  if (value_.empty()) {
    screen.put(b.x + 3, y, placeholder_, fgStyle(theme.textMuted), fieldW);
    screen.setCursor(b.x + 3, y);
  } else {
    std::string shown;
    if (masked_) {
      for (std::size_t i = 0; i < value_.size(); ++i) shown += "•";
    } else {
      shown = utf8::fromU32(value_);
    }
    // Show the tail when the value is longer than the field.
    std::u32string u = utf8::toU32(shown);
    while (utf8::width(utf8::fromU32(u)) > fieldW - 1 && !u.empty()) u.erase(u.begin());
    int end = screen.put(b.x + 3, y, utf8::fromU32(u), fgStyle(theme.text), fieldW);
    screen.setCursor(end, y);
  }
  screen.put(b.x + 2, b.y + b.h - 2, "enter confirm", fgStyle(theme.textMuted), b.w - 4);
}

}  // namespace hermit::tui
