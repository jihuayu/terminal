#include <stdint.h>

extern int32_t kova_test_main(int32_t argc, const char* const* argv);

int main(int argc, const char** argv) {
    return (int)kova_test_main((int32_t)argc, argv);
}
