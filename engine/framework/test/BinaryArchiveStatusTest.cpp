#include <core/archive/MemoryStreamArchive.h>
#include <framework/serialization/BinaryArchive.h>
#include <gtest/gtest.h>

using namespace sky;

namespace {
    class FailingOutput : public OStreamArchive {
    public:
        explicit FailingOutput(std::ostream &stream) : OStreamArchive(stream)
        {
        }
        bool SaveRaw(const char *, size_t) override
        {
            ++calls;
            return false;
        }
        uint32_t calls = 0;
    };
} // namespace

TEST(BinaryArchiveStatus, ShortReadIsStickyWithoutStreamFailbit)
{
    const char         bytes[] = {1, 2, 3};
    IMemoryArchive     input(bytes, sizeof(bytes));
    BinaryInputArchive reader(input);
    uint32_t           value = 0;
    reader.LoadValue(value);
    EXPECT_FALSE(reader.IsValid());
    EXPECT_TRUE(input.GetStream().good());
    uint32_t unchanged = 42;
    reader.LoadValue(unchanged);
    EXPECT_EQ(unchanged, 42U);
    EXPECT_FALSE(reader.IsValid());
}

TEST(BinaryArchiveStatus, FailedWriteIsSticky)
{
    OMemoryArchive      bytes;
    FailingOutput       output(bytes.GetStream());
    BinaryOutputArchive writer(output);
    writer.SaveValue(42U);
    EXPECT_FALSE(writer.IsValid());
    writer.SaveValue(43U);
    EXPECT_FALSE(writer.IsValid());
    EXPECT_EQ(output.calls, 1U);
}

TEST(BinaryArchiveStatus, OversizedStringPreservesPreviousOutput)
{
    OMemoryArchive encoded;
    encoded.Save(uint32_t{UINT32_MAX});
    IMemoryArchive     bytes(encoded.Data(), encoded.Size());
    BinaryInputArchive archive(bytes);
    std::string        retained = "previous";
    archive.LoadValue(retained);
    EXPECT_FALSE(archive.IsValid());
    EXPECT_EQ(retained, "previous");
}

TEST(BinaryArchiveStatus, LoadEnumU32ChecksRangeBeforeNarrowingAndPreservesOutput)
{
    enum class SmallEnum : uint8_t { A = 0, B = 1, END };
    OMemoryArchive      validBytes;
    BinaryOutputArchive writer(validBytes);
    writer.SaveEnumU32(SmallEnum::B);
    IMemoryArchive     validInput(validBytes.Data(), validBytes.Size());
    BinaryInputArchive validReader(validInput);
    SmallEnum          loaded = SmallEnum::A;
    validReader.LoadEnumU32(loaded);
    EXPECT_TRUE(validReader.IsValid());
    EXPECT_EQ(loaded, SmallEnum::B);

    for (const uint32_t bad : {static_cast<uint32_t>(SmallEnum::END), 256u}) {
        OMemoryArchive encoded;
        encoded.Save(bad);
        IMemoryArchive     input(encoded.Data(), encoded.Size());
        BinaryInputArchive reader(input);
        SmallEnum          retained = SmallEnum::B;
        reader.LoadEnumU32(retained);
        EXPECT_FALSE(reader.IsValid());
        EXPECT_EQ(retained, SmallEnum::B);
    }
}
