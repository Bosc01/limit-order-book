// itch_synth OUT.gz: writes the synthetic ITCH day from itch_synth.hpp.
#include "tests/itch_synth.hpp"

int main(int argc, char** argv) {
    return argc == 2 && itchtest::write_gz(argv[1], itchtest::synthetic_day()) ? 0 : 1;
}
