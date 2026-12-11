#pragma once
#include "fb.h"
#include <concepts>
#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

template <typename T>
concept particle = requires(T a) {
  { a.x } -> std::convertible_to<int>;
  { a.y } -> std::convertible_to<int>;
  { a.life } -> std::convertible_to<int>;
};

template <particle P, typename Data> struct particle_system {
  struct callbacks {
    std::function<void(P &, Data &, float)> update_particle;
    std::function<void(Data &, float)> update_data;
    std::function<wchar_t(const P &)> get_char;
    std::function<P(Data &)> init_particle;
    std::function<Data()> init_data;
    std::function<void(P &, Data &)> reset_particle;
  };

  particle_system(std::size_t count, callbacks cb)
      : _cb(std::move(cb)), data(_cb.init_data()) {
    _particles.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      _particles.push_back(_cb.init_particle(data));
    }
  }

  std::vector<P> &particles() { return _particles; }
  const std::vector<P> &particles() const { return _particles; }

  void update(float dt) {
    _cb.update_data(data, dt);

    // Callbacks run concurrently: they must synchronize any shared writes.
    const auto count = static_cast<std::ptrdiff_t>(_particles.size());
#pragma omp parallel for schedule(static)
    for (std::ptrdiff_t i = 0; i < count; ++i) {
      auto &p = _particles[static_cast<std::size_t>(i)];
      if (p.life-- <= 0) {
        _cb.reset_particle(p, data);
      }
      _cb.update_particle(p, data, dt);
    }
  }

  template <int W, int H> void print(fb<W, H> &f) const {
    for (const auto &p : _particles) {
      f.set(p.x, p.y, _cb.get_char(p));
    }
  }

private:
  callbacks _cb;
  std::vector<P> _particles;

public:
  Data data;
};
