#include <ds3d/common/func_utils.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>

static void
expect_width(const char *name, ds3d::DataType type, uint32_t want)
{
    uint32_t got = ds3d::dataTypeBytes(type);
    if (got != want) {
        std::fprintf(stderr, "FAIL %s got %u want %u\n", name, got, want);
        std::exit(1);
    }
    std::printf("%s %u\n", name, got);
}

static int
check_sizes(void)
{
    expect_width("kFp32", ds3d::DataType::kFp32, sizeof(float));
    expect_width("kFp16", ds3d::DataType::kFp16, sizeof(int16_t));
    expect_width("kInt8", ds3d::DataType::kInt8, sizeof(int8_t));
    expect_width("kInt32", ds3d::DataType::kInt32, sizeof(int32_t));
    expect_width("kInt16", ds3d::DataType::kInt16, sizeof(int16_t));
    expect_width("kUint8", ds3d::DataType::kUint8, sizeof(uint8_t));
    expect_width("kUint16", ds3d::DataType::kUint16, sizeof(uint16_t));
    expect_width("kUint32", ds3d::DataType::kUint32, sizeof(uint32_t));
    expect_width("kDouble", ds3d::DataType::kDouble, sizeof(double));
    expect_width("kInt64", ds3d::DataType::kInt64, sizeof(int64_t));
    std::printf("SIZES_OK\n");
    return 0;
}

static int
check_sentinel(void)
{
    uint32_t got = ds3d::dataTypeBytes(static_cast<ds3d::DataType>(-1));
    if (got != 0) {
        std::fprintf(stderr, "FAIL sentinel got %u\n", got);
        return 1;
    }
    std::printf("SENTINEL_OK\n");
    return 0;
}

static int
check_invalid(void)
{
    std::printf("INVALID_WILL_ABORT\n");
    std::fflush(stdout);
    uint32_t got = ds3d::dataTypeBytes(static_cast<ds3d::DataType>(99));
    if (got != 0) {
        std::fprintf(stderr, "FAIL invalid got %u\n", got);
        return 1;
    }
    std::printf("NDEBUG_INVALID_OK\n");
    return 0;
}

int
main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "sizes";
    if (std::strcmp(mode, "sizes") == 0) {
        return check_sizes();
    }
    if (std::strcmp(mode, "sentinel") == 0) {
        return check_sentinel();
    }
    if (std::strcmp(mode, "invalid") == 0) {
        return check_invalid();
    }
    std::fprintf(stderr, "usage: %s sizes|sentinel|invalid\n", argv[0]);
    return 2;
}
