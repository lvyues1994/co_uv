// Compile-only regression: Windows COM headers define `interface` as a macro
// for `struct`, and other SDK headers commonly define `small`, `near`, and
// `far`. Public uvco headers must still parse when those names are macros.
#define interface struct
#define small char
#define near
#define far
#include "uvco/uvco.hpp"
#include "test.hpp"

TEST_CASE("public headers compile when common Windows macros are defined") {
    CHECK(UV_VERSION_MAJOR >= 1);
}

UVCO_TEST_MAIN
