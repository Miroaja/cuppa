#pragma once
#include <chrono>
#include <thread>

// Sleeps for whatever part of the frame budget is left after `elapsed`.
inline void sleep_remaining(std::chrono::milliseconds budget,
                            std::chrono::milliseconds elapsed) {
  if (elapsed < budget) {
    std::this_thread::sleep_for(budget - elapsed);
  }
}
