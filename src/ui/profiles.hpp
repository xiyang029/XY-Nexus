#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "ui/settings.hpp"

namespace nexus::ui {
struct Profiles {
  enum Group : unsigned { Look = 1, Dlss = 2, Frames = 4 };
  enum class Action { None, Save, Rename, Overwrite, Delete };
  struct Snapshot {
    std::string name;
    Settings values;
    unsigned groups = 0;
  } active;
  struct Undo { Snapshot previous; Settings values; unsigned groups; };
  std::optional<Undo> undo;
  std::filesystem::path directory;
  std::vector<std::string> names;
  std::string selected, message;
  unsigned scope = Look | Dlss;
  std::string input;
  Action action = Action::None;
  bool refresh_pending = true;
  bool restart = false;
  bool canLoad() const { return !selected.empty() && selected != active.name; }
  bool modified(const Settings&) const;
  void refresh();
  void save(const Settings&, std::string name, bool overwrite);
  void renameSelected(std::string name);
  void eraseSelected();
  void load(Settings&);
  void revert(Settings&);
};
}  // namespace nexus::ui
