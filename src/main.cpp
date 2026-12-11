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
#include <poll.h>
#include <unistd.h>
#include <optional>
#include <random>
#include <string>
#include <string_view>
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
// The flow field is sampled onto a grid this many times finer than the field.
constexpr int flow_res = 3;
constexpr int flow_w = field_width * flow_res + 1;
constexpr int flow_h = field_height * flow_res + 1;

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
  bool flow_field = false;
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

// One plane wave of the stream function that defines the flow field.
struct flow_wave {
  float kx, ky;
  float omega;
  float phase;
  float amplitude;
};

struct steam_data {
  field thermal = {};
  field d_thermal = {};
  field_gradient g_thermal = {};
  float t = 0;
  int particle_count = default_particle_count;
  bool heat_equation = false;
  bool flow_field = false;
  std::vector<flow_wave> waves;
  std::vector<std::pair<float, float>> flow;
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

// Octaves of plane waves, from large swirls down to micro eddies. Small eddies
// carry less energy (velocity ~ wavelength^(1/2)) but turn over faster.
std::vector<flow_wave> make_waves() {
  constexpr int octaves = 5;
  constexpr int waves_per_octave = 3;
  constexpr float largest_wavelength = 40.0f;
  std::mt19937 gen{std::random_device{}()};
  std::uniform_real_distribution<float> jitter(0.8f, 1.25f);
  std::uniform_real_distribution<float> angle(0.0f, 2.0f * pi);
  std::uniform_real_distribution<float> speed(0.3f, 1.0f);
  std::uniform_real_distribution<float> phase(0.0f, 2.0f * pi);
  std::bernoulli_distribution flip(0.5);

  std::vector<flow_wave> waves;
  for (int o = 0; o < octaves; ++o) {
    const float octave_wavelength =
        largest_wavelength / static_cast<float>(1 << o);
    const float velocity = std::sqrt(octave_wavelength / largest_wavelength);
    for (int i = 0; i < waves_per_octave; ++i) {
      const float k = 2.0f * pi / (octave_wavelength * jitter(gen));
      const float a = angle(gen);
      const float omega = speed(gen) * std::pow(k, 2.0f / 3.0f);
      waves.push_back({.kx = k * std::cos(a),
                       .ky = k * std::sin(a),
                       .omega = flip(gen) ? omega : -omega,
                       .phase = phase(gen),
                       .amplitude = velocity / k});
    }
  }
  return waves;
}

// Velocity of the divergence-free field (d psi/dy, -d psi/dx), where
// psi = sum of amplitude * sin(k . p + omega * t + phase).
std::pair<float, float> eval_flow(const steam_data &d, float x, float y) {
  float vx = 0.0f, vy = 0.0f;
  for (const auto &w : d.waves) {
    const float c =
        w.amplitude * std::cos(w.kx * x + w.ky * y + w.omega * d.t + w.phase);
    vx += c * w.ky;
    vy -= c * w.kx;
  }
  return {vx, vy};
}

// Evaluates the field once per frame, so particles only need a lookup.
void update_flow_grid(steam_data &d) {
  d.flow.resize(flow_w * flow_h);
#pragma omp parallel for
  for (int i = 0; i < flow_w * flow_h; ++i) {
    const float x = static_cast<float>(i % flow_w) / flow_res;
    const float y = static_cast<float>(i / flow_w) / flow_res;
    d.flow[i] = eval_flow(d, x, y);
  }
}

std::pair<float, float> flow_at(const steam_data &d, float x, float y) {
  const float fx = std::clamp(x * flow_res, 0.0f, flow_w - 1.001f);
  const float fy = std::clamp(y * flow_res, 0.0f, flow_h - 1.001f);
  const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
  const float tx = fx - static_cast<float>(ix);
  const float ty = fy - static_cast<float>(iy);
  const auto &a = d.flow[ix + flow_w * iy];
  const auto &b = d.flow[ix + 1 + flow_w * iy];
  const auto &c = d.flow[ix + flow_w * (iy + 1)];
  const auto &e = d.flow[ix + 1 + flow_w * (iy + 1)];
  const auto lerp = [](float p, float q, float t) { return p + (q - p) * t; };
  return {lerp(lerp(a.first, b.first, tx), lerp(c.first, e.first, tx), ty),
          lerp(lerp(a.second, b.second, tx), lerp(c.second, e.second, tx), ty)};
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
  float taken = 0.0f;
  const float refill = 12.0f * (1.0f - 1.0f / count);
#pragma omp atomic capture
  {
    taken = layer;
    layer = refill;
  }
  s.heat = taken / count;
  s.x += std::cos(100000.12323f * d.t);
  s.y += std::cos(5103000.126498f * d.t);
  s.dy += std::cos(5103000.126498f * d.t) * 2.0f;
}

void update_particle(steam &s, steam_data &d, float dt) {
  const auto [gx, gy] = d.g_thermal[cell(s.x, s.y)];
  float &here = d.thermal[cell(s.x, s.y)];
  float left = 0.0f;
#pragma omp atomic capture
  left = here *= 0.5f;
  s.heat += left;

  s.dx += -s.dx * 0.1f * dt;
  s.dy += -s.dy * 0.1f * dt;

  s.dx += -gx * 7.0f * dt;
  s.dy += -gy * 7.0f * dt;

  s.dy += (-s.heat * 0.7f + 0.1f) * dt;
  if (d.flow_field) {
    // Steer toward the flow velocity so the wind cannot build up speed.
    constexpr float flow_speed = 1.5f;
    constexpr float flow_relax = 2.0f;
    const auto [fx, fy] = flow_at(d, s.x, s.y);
    const float strength = std::clamp(0.25f + s.heat, 0.0f, 1.0f);
    s.dx += (fx * flow_speed * strength - s.dx) * flow_relax * dt;
    s.dy += fy * flow_speed * strength * flow_relax * dt;
  } else {
    s.dx += std::cos(s.heat * 100000.0f) * s.heat * 1.1f * dt;
    s.dx += 0.5f * dt * std::cos(s.heat * 500000.0f) * s.heat;
    s.dx += dt * std::cos(d.t / 2.0f) * 16.0f *
            std::sin(s.y / field_height * pi * 2.0f * 3.0f);
  }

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
  float &target = d.thermal[cell(s.x, s.y)];
#pragma omp atomic
  target += s.heat;
}

void update_data(steam_data &d, float dt) {
  d.t += dt;
  if (d.flow_field) {
    update_flow_grid(d);
  }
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

constexpr int key_ctrl_d = 4;

// True when stdin was closed: it is readable, yet getch found nothing.
bool stdin_closed() {
  pollfd fd{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  return poll(&fd, 1, 0) > 0 && (fd.revents & (POLLIN | POLLHUP | POLLERR));
}

void print_usage(std::ostream &out) {
  out << "usage: cuppa [-t] [-f] [particle_count]\n"
         "  -t              enable the heat equation (slower, more fluid)\n"
         "  -f              move steam along a smooth flow field\n"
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
    if (arg == "-f") {
      opts.flow_field = true;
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

  setlocale(LC_ALL, "");
  initscr();
  cbreak();
  noecho();
  keypad(stdscr, TRUE);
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
             d.flow_field = opts->flow_field;
             if (d.flow_field) {
               d.waves = make_waves();
             }
             return d;
           },
       .reset_particle = reset_particle});

  fb<field_width, field_height> buf;
  field heat = {};
  float dt = 1.0f;

  while (!is_done) {
    const int key = getch();
    if (key == KEY_RESIZE) {
      erase();
    } else if (key == 'q' || key == 'Q' || key == key_ctrl_d) {
      break;
    } else if (key == ERR && stdin_closed()) {
      break;
    }

    const auto start = clock::now();

    system.update(dt);
    const auto &particles = system.particles();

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
