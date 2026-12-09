#include <iostream>

#include "bootstrap.hpp"

int main(int argc, char** argv) {
  return obsunix::app::run(argc, argv, std::cout, std::cerr);
}
