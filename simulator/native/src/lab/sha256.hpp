#pragma once
#include <string>
#include <vector>

namespace sim::lab {
// Lower-case hexadecimal, as in the records of tools/compare.py.
std::string sha256(const std::vector<unsigned char>& bytes);
}
