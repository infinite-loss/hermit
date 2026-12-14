// Modal dialogs. The app keeps a stack of these; the top one gets the keys.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "tui/input.hpp"
#include "tui/screen.hpp"
#include "tui/theme.hpp"

namespace hermit::tui {

class Dialog {
 public:
  virtual ~Dialog() = default;
  virtual void render(Screen& screen, const Theme& theme) = 0;
  virtual void onKey(const KeyEvent& key) = 0;
  bool closed() const { return closed_; }
  void close() { closed_ = true; }

 private:
  bool closed_ = false;
};

struct SelectItem {
  std::string label;
  std::string hint;      // right-aligned, muted
  std::string category;  // group header
  std::string value;     // opaque payload
  bool disabled = false; // informational row, cannot be chosen
};

// Filterable list, used for models, sessions, themes, agents and commands.
class SelectDialog : public Dialog {
 public:
  using Callback = std::function<void(const SelectItem&)>;

  SelectDialog(std::string title, std::vector<SelectItem> items, Callback onSelect);

  void setItems(std::vector<SelectItem> items);
  void setFooter(std::string footer) { footer_ = std::move(footer); }
  void selectValue(const std::string& value);
  // Fired when the highlighted row changes (live theme preview).
  Callback onHighlight;
  std::function<void()> onCancel;
  // Optional secondary action on ctrl+d (e.g. delete a session).
  Callback onDelete;

  void render(Screen& screen, const Theme& theme) override;
  void onKey(const KeyEvent& key) override;

  // Exposed for tests.
  std::vector<const SelectItem*> visibleItems() const;
  const SelectItem* highlighted() const;

 private:
  void refilter();
  void move(int delta);

  std::string title_;
  std::vector<SelectItem> items_;
  Callback onSelect_;
  std::string filter_;
  std::string footer_;
  std::vector<std::size_t> filtered_;  // indices into items_
  std::size_t selected_ = 0;           // index into filtered_
  std::size_t scroll_ = 0;
  bool browse_ = false;  // nothing selectable: arrow keys scroll instead
};

// Single-line text prompt (optionally masked, for API keys).
class InputDialog : public Dialog {
 public:
  using Callback = std::function<void(const std::string&)>;
  InputDialog(std::string title, std::string description, std::string placeholder, bool masked, Callback onSubmit);

  void setValue(const std::string& value);
  std::function<void()> onCancel;

  void render(Screen& screen, const Theme& theme) override;
  void onKey(const KeyEvent& key) override;

 private:
  std::string title_, description_, placeholder_;
  bool masked_;
  Callback onSubmit_;
  std::u32string value_;
};

}  // namespace hermit::tui
