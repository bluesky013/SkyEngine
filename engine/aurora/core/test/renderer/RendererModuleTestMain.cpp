#include <aurora/rhi/Instance.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    // Shared device and reflection callbacks outlive runtime module sessions.
    sky::aurora::Instance::Get();
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
