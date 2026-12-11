# cuppa

A hot cuppa joe, simulated in your terminal.

## Build and install

```bash
cmake -B build && cmake --build build
sudo cmake --install build
```

Requires a C++20 compiler, ncurses (wide character support) and OpenMP.

## Usage

```
cuppa [-t] [-f] [particle_count]
```

- `-t` enables the heat equation. It is slower and more fluid.
  It composes with `-f`.
- `-f` moves the steam along a smooth, swirling flow field instead of random jitter.
  Heat sets how strongly it pushes.
- `particle_count` sets the number of steam particles. Default: 5120.

Quit with `q`, Ctrl-C or Ctrl-D. It also quits when stdin closes.
