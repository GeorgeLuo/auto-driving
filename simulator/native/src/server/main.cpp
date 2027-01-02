#include "server/command.hpp"

int main(int argc, char** argv) {
    return sim::server_command(argc, argv, DEFAULT_CONFIG, DEFAULT_ASSETS);
}
