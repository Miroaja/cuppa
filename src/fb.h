#pragma once
#include <algorithm>
#include <array>
#include <ncurses.h>
#include <string>

template <int W, int H> struct fb {
  static_assert(W > 0 && H > 0, "frame buffer must not be empty");

  fb() { clear(); }

  void print() const {
    int term_w = 0, term_h = 0;
    getmaxyx(stdscr, term_h, term_w);
    const int origin_x = std::max((term_w - W) / 2 + 2, 0);
    const int origin_y = (term_h - H) / 2;

    for (int row = 0; row < H; ++row) {
      const auto first = _buffer.begin() + row * W;
      const std::wstring line(first, first + W);
      mvaddwstr(std::max(origin_y + row, 0), origin_x, line.c_str());
    }
  }

  void set(int x, int y, wchar_t c) {
    if (x < 0 || x >= W || y < 0 || y >= H) {
      return;
    }
    _buffer[x + W * y] = c;
  }

  void clear(wchar_t c = L' ') { _buffer.fill(c); }

private:
  std::array<wchar_t, W * H> _buffer;
};
