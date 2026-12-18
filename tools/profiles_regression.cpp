#include "ui/profiles.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace nexus::ui;

static void Check(bool ok) { if (!ok) throw std::runtime_error("profile regression"); }
template<class F> void Reject(F fn) {
  try { fn(); } catch (const std::exception&) { return; }
  throw std::runtime_error("unexpected success");
}
int main() try {
  Profiles p;
  const auto test_dir = "nexus-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  std::error_code ec;
  p.directory = std::filesystem::temp_directory_path(ec) / test_dir;
  if (ec || !std::filesystem::create_directory(p.directory, ec)) {
    if (ec && ec != std::errc::permission_denied) throw std::system_error(ec);
    p.directory = std::filesystem::current_path() / test_dir;
    Check(std::filesystem::create_directory(p.directory));
  }
  Settings s;
  s.intensity = 0.375f;
  s.keep_faces = true;
  s.passes[0].follow_pass1 = false;
  s.passes[0].intensity = 0.25f;
  s.dlss_render_scale[2] = 80;
  s.reflex_fps_cap = 90;
  s.xmx_generator = true;
  s.smooth_motion_mode = 1;
  for (unsigned mask = 1; mask <= 7; ++mask) {
    p.scope = mask;
    p.save(s, "测试", false);
    Reject([&]{p.save(s, "测试", false);});
    p.renameSelected("游戏设置");
    Check(p.names.size() == 1 && p.selected == "游戏设置");
    Settings current;
    current.panel_key = 88;
    current.snippet_path = "local";
    current.enabled = true;
    Check(!p.canLoad());
    p.load(current);
    Check(!p.undo);
    p.save(current, "previous", false);
    p.selected = "游戏设置";
    Check(p.canLoad());
    p.load(current);
    Check(!p.canLoad() && p.undo);
    p.load(current);
    Check(current.enabled && current.panel_key == 88 && current.snippet_path == "local");
    Check((current.intensity == s.intensity) == bool(mask & 1));
    Check((current.passes[0].intensity == 0.25f) == bool(mask & 1));
    Check(current.keep_faces == bool(mask & 1));
    Check((current.reflex_fps_cap == 90) == bool(mask & 2));
    Check((current.dlss_render_scale[2] == 80) == bool(mask & 2));
    Check(current.xmx_generator == bool(mask & 4) && current.smooth_motion_mode == (mask >> 2));
    Check(!p.modified(current));
    current.intensity = 0.5f;
    Check(p.modified(current) == bool(mask & 1));
    current.panel_key = 89;
    p.revert(current);
    Check(p.active.name == "previous" && p.canLoad());
    Check(current.panel_key == 89 && !p.undo && !current.xmx_generator && !current.reflex_fps_cap);
    Check(current.intensity == ((mask & 1) ? 1.f : 0.5f));
    p.save(current, p.selected, true);
    p.active = {};
    p.load(current);
    p.revert(current);
    Check(p.active.name.empty() && !p.undo && p.canLoad());
    std::ofstream(p.directory / L"游戏设置.ini", std::ios::app) << "Language=1";
    current.intensity = 0.75f;
    Reject([&]{p.load(current);});
    Check(current.intensity == 0.75f);
    p.eraseSelected();
    Check(p.selected == "previous");
    p.eraseSelected();
    Check(p.names.empty());
  }
  p.scope = Profiles::Look;
  Settings current;
  p.save(s, "source", false);
  p.save(current, "previous", false);
  p.selected = "source";
  p.load(current);
  p.selected = "previous";
  p.save(current, p.selected, true);
  p.revert(current);
  Check(p.active.name == "previous" && p.modified(current));
  p.selected = "source";
  p.load(current);
  Check(std::filesystem::remove(p.directory / "previous.ini"));
  Check(std::filesystem::remove(p.directory / "source.ini"));
  p.refresh();
  Check(p.active.name.empty() && p.selected.empty());
  p.revert(current);
  Check(p.active.name.empty() && current.intensity == Settings{}.intensity);
  for (auto name : {"../bad", "CON", "", "A:B", "aaa."}) Reject([&]{p.save(s, name, false);});
  Check(std::filesystem::remove(p.directory));
  std::cout << "PASS all 7 scopes, Unicode CRUD, isolation, undo, invalid input";
} catch (const std::exception& e) { std::cerr << e.what(); return 1; }
