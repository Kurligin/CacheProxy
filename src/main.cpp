#include <iostream>

#include "cacheproxy/app.hpp"

int main(int argc, char* argv[]) { return cacheproxy::runApp(argc, argv, std::cout, std::cerr); }
