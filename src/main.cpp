#include "ps.h"
#include "sync.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <iostream>
#include <locale>
#include <ncurses.h>
#include <omp.h>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr int field_width = 34;
constexpr int field_height = 60;
constexpr int cup_top = field_height / 2;
constexpr int cup_rows = 19;
constexpr int cup_rim_rows = 2;
constexpr int default_particle_count = 1024 * 5;
constexpr float pi = 3.1415f;

constexpr std::wstring_view cup =
    L"     _.---------------._          "
    L" ,-''XXXXXXXXXXXXXXXXXXX''-.      "
    L"|;XXXXXXXXXXXXXXXXXXXXXXXXX;|     "
    L"|;--.XXXXXXXXXXXXXXXXXXX.--;|     "
    L"|;   `-----------------`_.-----   "
    L"|;                   -''__     \\  "
    L"|;                        \\     \\ "
    L"|;                         \\     |"
    L"|;                         ;|    |"
    L"|;                         ;|    |"
    L"|;                         ;|    |"
    L"|;                         ;|    |"
    L"|;                         ;|    ⌡"
    L"|;                         /    / "
    L"|;                    <   /  __/  "
    L"|;                     \\_/--^     "
    L"|;                         ;|     "
    L" `||.                   .||`      "
    L"     `;;;;;;;;;;;;;;;;;`          ";
static_assert(cup.size() == field_width * cup_rows,
              "cup art must be field_width x cup_rows");

using field = std::array<float, field_width * field_height>;
using field_gradient = std::array<std::pair<float, float>, field_width * field_height>;

struct options {
  int particle_count = default_particle_count;
  bool heat_equation = false;
};

struct steam {
  float x = 0, y = 0;
  float dx = 0, dy = 0;
  float start_y = 0;
  int life = 0;
  float heat = 0;
  int id = 0;
  std::uint64_t reset_count = 0;
};

struct steam_data {
  field thermal = {};
  field d_thermal = {};
  field_gradient g_thermal = {};
  float t = 0;
  int particle_count = default_particle_count;
  bool heat_equation = false;
  std::vector<float> start_xs;
};

using steam_system = particle_system<steam, steam_data>;

int cell(float x, float y) {
  return std::clamp<int>(x, 0, field_width - 1) +
         field_width * std::clamp<int>(y, 0, field_height - 1);
}

bool on_border(int x, int y) {
  return x == 0 || x == field_width - 1 || y == 0 || y == field_height - 1;
}

wchar_t steam_char(float heat) {
  constexpr std::array<wchar_t, 14> ramp = {
      L' ', L'\'', L',', L'.', L':', L'⡈', L'⡪',
      L'⣒', L'⣕',  L'⣫', L'⣿', L'░', L'▒', L'▓',
  };
  const float level =
      std::tanh(std::pow(std::max(heat, 0.0f), 1.0f / 4.0f) * 5.0f);
  return ramp[std::clamp<int>(level * static_cast<float>(ramp.size()) + 0.1f, 0,
                              static_cast<int>(ramp.size()) - 1)];
}

void place_at_start(steam &s, const steam_data &d) {
  s.x = d.start_xs[(s.id + s.reset_count) % d.start_xs.size()];
  s.y = s.start_y;
  s.dx = 0;
  s.dy = -10;
  s.life = 300;
}

steam init_particle(steam_data &d) {
  static std::mt19937 gen{std::random_device{}()};
  static std::normal_distribution<float> normal(0, 2.5f);

  steam s;
  s.id = static_cast<int>(d.start_xs.size());
  s.x = normal(gen) * 1.5f + field_width / 2.0f - 2.5f;
  s.y = 31.5f + normal(gen) / 2;
  s.start_y = s.y;
  d.start_xs.push_back(s.x);

  s.reset_count = 1;
  place_at_start(s, d);
  return s;
}

void reset_particle(steam &s, steam_data &d) {
  ++s.reset_count;
  place_at_start(s, d);

  const auto count = static_cast<float>(d.particle_count);
  float &layer = d.thermal[cell(s.x, s.y)];
  s.heat = layer / count;
  layer = 12.0f * (1.0f - 1.0f / count);
  s.x += std::cos(100000.12323f * d.t);
  s.y += std::cos(5103000.126498f * d.t);
  s.dy += std::cos(5103000.126498f * d.t) * 2.0f;
}

void update_particle(steam &s, steam_data &d, float dt) {
  const auto [gx, gy] = d.g_thermal[cell(s.x, s.y)];
  float &here = d.thermal[cell(s.x, s.y)];
  here *= 0.5f;
  s.heat += here;

  s.dx += -s.dx * 0.1f * dt;
  s.dy += -s.dy * 0.1f * dt;

  s.dx += -gx * 7.0f * dt;
  s.dy += -gy * 7.0f * dt;

  s.dy += (-s.heat * 0.7f + 0.1f) * dt;
  s.dx += std::cos(s.heat * 100000.0f) * s.heat * 1.1f * dt;
  s.dx += 0.5f * dt * std::cos(s.heat * 500000.0f) * s.heat;
  s.dx += dt * std::cos(d.t / 2.0f) * 16.0f *
          std::sin(s.y / field_height * pi * 2.0f * 3.0f);

  s.y += s.dy * dt;
  s.x += s.dx * dt;

  s.heat -= 2 * dt;

  if (s.x < 0 || s.x >= field_width || s.y < 0 || s.y >= cup_top + 6) {
    s.life = 0;
  }
  if (s.dy >= 2.0f) {
    s.life = 0;
  }

  if (s.x <= 1 || s.x >= field_width - 2 || s.y <= 1 ||
      s.y >= field_height - 2) {
    return;
  }
  s.heat *= 0.5f;
  d.thermal[cell(s.x, s.y)] += s.heat;
}

void update_data(steam_data &d, float dt) {
  d.t += dt;
  if (!d.heat_equation) {
    return;
  }

  constexpr int cells = field_width * field_height;

#pragma omp parallel for
  for (int i = 0; i < cells; i++) {
    if (on_border(i % field_width, i / field_width)) {
      d.thermal[i] = 0;
      d.d_thermal[i] = 0;
      continue;
    }
    d.thermal[i] += d.d_thermal[i] * dt;
  }

#pragma omp parallel for
  for (int i = 0; i < cells; i++) {
    const int x = i % field_width, y = i / field_width;
    if (on_border(x, y)) {
      continue;
    }

    const float center = d.thermal[i];
    const float gx =
        (d.thermal[i + 1] - 2 * center + d.thermal[i - 1]) / 2.0f;
    const float gy = (d.thermal[i + field_width] - 2 * center +
                      d.thermal[i - field_width]) /
                     2.0f;
    d.g_thermal[i] = {gx, gy};
  }

#pragma omp parallel for
  for (int i = 0; i < cells; i++) {
    const auto [gx, gy] = d.g_thermal[i];
    d.d_thermal[i] = 3.5f * (gx + gy);
    d.thermal[i] *= 0.99f;
  }
}

// Draws cup rows [first, last). Coffee surface is hidden where steam is shown.
void draw_cup(fb<field_width, field_height> &buf, int first, int last,
              const field *steam_heat) {
  for (int row = first; row < last; ++row) {
    for (int x = 0; x < field_width; ++x) {
      const wchar_t c = cup[x + field_width * row];
      const int y = row + cup_top;
      if (c != L'X') {
        buf.set(x, y, c);
      } else if (steam_heat == nullptr ||
                 steam_char((*steam_heat)[x + field_width * y]) == L' ') {
        buf.set(x, y, L'░');
      }
    }
  }
}

void accumulate_heat(const std::vector<steam> &particles, field &heat) {
  heat.fill(0.0f);
  for (const auto &p : particles) {
    const int x = static_cast<int>(p.x), y = static_cast<int>(p.y);
    if (x < 0 || x >= field_width || y < 0 || y >= field_height) {
      continue;
    }
    heat[x + field_width * y] += p.heat;
  }
}

std::atomic_bool is_done = false;

void request_stop(int) { is_done = true; }

void watch_stdin() {
  std::string line;
  while (std::getline(std::cin, line)) {
  }
  is_done = true;
}

void print_usage(std::ostream &out) {
  out << "usage: cuppa [-t] [particle_count]\n"
         "  -t              enable the heat equation (slower, more fluid)\n"
         "  particle_count  number of steam particles, default "
      << default_particle_count << "\n";
}

std::optional<options> parse_args(int argc, const char *const *argv) {
  options opts;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-t") {
      opts.heat_equation = true;
      continue;
    }
    try {
      std::size_t pos = 0;
      opts.particle_count = std::stoi(arg, &pos);
      if (pos < arg.size() || opts.particle_count <= 0) {
        throw std::invalid_argument(arg);
      }
    } catch (const std::logic_error &) {
      std::cerr << "invalid argument: " << arg << '\n';
      print_usage(std::cerr);
      return std::nullopt;
    }
  }
  return opts;
}

} // namespace

int main(int argc, const char **argv) {
  using namespace std::chrono_literals;
  using clock = std::chrono::steady_clock;

  const auto opts = parse_args(argc, argv);
  if (!opts) {
    return 1;
  }

  omp_set_num_threads(std::max(1, omp_get_max_threads() / 4));
  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
  std::thread(watch_stdin).detach();

  setlocale(LC_ALL, "");
  initscr();
  curs_set(0);
  timeout(0);

  steam_system system(
      static_cast<std::size_t>(opts->particle_count),
      {.update_particle = update_particle,
       .update_data = update_data,
       .get_char = [](const steam &s) { return steam_char(s.heat); },
       .init_particle = init_particle,
       .init_data =
           [&opts] {
             steam_data d;
             d.particle_count = opts->particle_count;
             d.heat_equation = opts->heat_equation;
             return d;
           },
       .reset_particle = reset_particle});

  fb<field_width, field_height> buf;
  field heat = {};
  float dt = 1.0f;

  while (!is_done) {
    if (getch() == KEY_RESIZE) {
      erase();
    }

    const auto start = clock::now();

    system.update(dt);
    auto &particles = system.particles();
    std::sort(particles.begin(), particles.end(),
              [](const steam &a, const steam &b) { return a.heat < b.heat; });

    buf.clear();
    draw_cup(buf, 0, cup_rim_rows, nullptr);

    accumulate_heat(particles, heat);
    const auto count = static_cast<float>(opts->particle_count);
    for (int y = 0; y < field_height; ++y) {
      for (int x = 0; x < field_width; ++x) {
        const wchar_t c = steam_char(heat[x + field_width * y] / count);
        if (c != L' ') {
          buf.set(x, y, c);
        }
      }
    }
    draw_cup(buf, cup_rim_rows, cup_rows, &heat);

    buf.print();
    const int term_w = getmaxx(stdscr), term_h = getmaxy(stdscr);
    const int label_y = (term_h - field_height) / 2 + 43;
    attron(A_ITALIC);
    mvaddwstr(std::clamp(label_y, 0, term_h - 2), std::max(term_w / 2 - 4, 0),
              L"Enjoy :)");
    attroff(A_ITALIC);
    refresh();

    sleep_remaining(16ms, std::chrono::duration_cast<std::chrono::milliseconds>(
                              clock::now() - start));
    dt = std::min(std::chrono::duration<float>(clock::now() - start).count(),
                  1.0f / 60.0f);
  }
  endwin();
}
