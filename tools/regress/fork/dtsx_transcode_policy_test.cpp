// SPDX-License-Identifier: GPL-2.0-or-later
// Host regression test for LibreELEC-Hades DTS:X & DTS-HD MA transcoding policy,
// user-supplied AArch64 libHwAudio_dtsx.so ELF64 symbol gate, and speaker-plane mapping.

#include "AEDTSXTranscodePolicy.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{

constexpr int kCodecAc3 = 0x15003;
constexpr int kCodecDts = 0x15004;
constexpr int kCodecEac3 = 0x15028;
constexpr int kCodecTrueHd = 0x1502c;
constexpr int kCodecFlac = 0x1500c;
constexpr int kCodecAvs3a = 0x15820;
constexpr int kCodecDtsxP2 = 0x15821;

struct Elf64EhdrTest
{
  uint8_t e_ident[16];
  uint16_t e_type;
  uint16_t e_machine;
  uint32_t e_version;
  uint64_t e_entry;
  uint64_t e_phoff;
  uint64_t e_shoff;
  uint32_t e_flags;
  uint16_t e_ehsize;
  uint16_t e_phentsize;
  uint16_t e_phnum;
  uint16_t e_shentsize;
  uint16_t e_shnum;
  uint16_t e_shstrndx;
};

struct Elf64ShdrTest
{
  uint32_t sh_name;
  uint32_t sh_type;
  uint64_t sh_flags;
  uint64_t sh_addr;
  uint64_t sh_offset;
  uint64_t sh_size;
  uint32_t sh_link;
  uint32_t sh_info;
  uint64_t sh_addralign;
  uint64_t sh_entsize;
};

struct Elf64SymTest
{
  uint32_t st_name;
  uint8_t st_info;
  uint8_t st_other;
  uint16_t st_shndx;
  uint64_t st_value;
  uint64_t st_size;
};

void WriteSyntheticElf64(const std::filesystem::path& path,
                         uint8_t elfClass,
                         uint16_t machine,
                         const std::vector<std::string>& exportedSymbols)
{
  std::string dynstr;
  dynstr.push_back('\0');

  std::vector<Elf64SymTest> syms(1); // null symbol 0
  for (const auto& name : exportedSymbols)
  {
    Elf64SymTest sym{};
    sym.st_name = static_cast<uint32_t>(dynstr.size());
    sym.st_info = 0x12; // STB_GLOBAL | STT_FUNC
    sym.st_shndx = 1;   // defined
    sym.st_value = 0x1000;
    sym.st_size = 64;
    dynstr.append(name);
    dynstr.push_back('\0');
    syms.push_back(sym);
  }

  const uint64_t dynsymOff = sizeof(Elf64EhdrTest);
  const uint64_t dynsymSize = syms.size() * sizeof(Elf64SymTest);
  const uint64_t dynstrOff = dynsymOff + dynsymSize;
  const uint64_t dynstrSize = dynstr.size();
  const uint64_t shOff = (dynstrOff + dynstrSize + 7u) & ~uint64_t{7u};

  Elf64EhdrTest ehdr{};
  ehdr.e_ident[0] = 0x7f;
  ehdr.e_ident[1] = 'E';
  ehdr.e_ident[2] = 'L';
  ehdr.e_ident[3] = 'F';
  ehdr.e_ident[4] = elfClass;
  ehdr.e_ident[5] = 1; // ELFDATA2LSB
  ehdr.e_ident[6] = 1;
  ehdr.e_type = 3; // ET_DYN
  ehdr.e_machine = machine;
  ehdr.e_version = 1;
  ehdr.e_ehsize = sizeof(Elf64EhdrTest);
  ehdr.e_shoff = shOff;
  ehdr.e_shentsize = sizeof(Elf64ShdrTest);
  ehdr.e_shnum = 3;

  Elf64ShdrTest shNull{};
  Elf64ShdrTest shDynsym{};
  shDynsym.sh_type = 11; // SHT_DYNSYM
  shDynsym.sh_offset = dynsymOff;
  shDynsym.sh_size = dynsymSize;
  shDynsym.sh_link = 2; // .dynstr
  shDynsym.sh_entsize = sizeof(Elf64SymTest);

  Elf64ShdrTest shDynstr{};
  shDynstr.sh_type = 3; // SHT_STRTAB
  shDynstr.sh_offset = dynstrOff;
  shDynstr.sh_size = dynstrSize;

  std::vector<uint8_t> buf(static_cast<std::size_t>(shOff + 3 * sizeof(Elf64ShdrTest)), 0);
  std::memcpy(buf.data(), &ehdr, sizeof(ehdr));
  std::memcpy(buf.data() + dynsymOff, syms.data(), static_cast<std::size_t>(dynsymSize));
  std::memcpy(buf.data() + dynstrOff, dynstr.data(), static_cast<std::size_t>(dynstrSize));
  std::memcpy(buf.data() + shOff + 0 * sizeof(Elf64ShdrTest), &shNull, sizeof(shNull));
  std::memcpy(buf.data() + shOff + 1 * sizeof(Elf64ShdrTest), &shDynsym, sizeof(shDynsym));
  std::memcpy(buf.data() + shOff + 2 * sizeof(Elf64ShdrTest), &shDynstr, sizeof(shDynstr));

  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

void TestLibraryGate()
{
  using namespace AE::DTSX;
  const auto tmpDir = std::filesystem::temp_directory_path() / "dtsx_policy_test_tmp";
  std::filesystem::create_directories(tmpDir);

  assert(ValidateLibrary((tmpDir / "nonexistent.so").string()) == LibraryStatus::MISSING);
  assert(LibraryErrorStringId(LibraryStatus::MISSING) == 64221u);

  const auto validSo = tmpDir / "valid_arm64.so";
  WriteSyntheticElf64(validSo, 2 /* ELFCLASS64 */, 183 /* EM_AARCH64 */,
                      {"DTS_Xcoder_Transcode_API_GetSizeOf",
                       "DTS_Xcoder_Transcode_API_Initialize",
                       "DTS_Xcoder_Transcode_API_Process",
                       "DTS_Xcoder_Transcode_API_Deinitialize"});
  assert(ValidateLibrary(validSo.string()) == LibraryStatus::OK);
  assert(LibraryErrorStringId(LibraryStatus::OK) == 0u);

  const auto arm32So = tmpDir / "invalid_arm32.so";
  WriteSyntheticElf64(arm32So, 1 /* ELFCLASS32 */, 40 /* EM_ARM */,
                      {"DTS_Xcoder_Transcode_API_Process"});
  assert(ValidateLibrary(arm32So.string()) == LibraryStatus::NOT_AARCH64_ELF);
  assert(LibraryErrorStringId(LibraryStatus::NOT_AARCH64_ELF) == 64222u);

  const auto decodeOnlySo = tmpDir / "decode_only_arm64.so";
  WriteSyntheticElf64(decodeOnlySo, 2 /* ELFCLASS64 */, 183 /* EM_AARCH64 */,
                      {"dtsx_decoder_init", "dtsx_decoder_process"});
  assert(ValidateLibrary(decodeOnlySo.string()) == LibraryStatus::MISSING_XCODER_SYMBOLS);
  assert(LibraryErrorStringId(LibraryStatus::MISSING_XCODER_SYMBOLS) == 64223u);

  std::filesystem::remove_all(tmpDir);
}

void TestCategoryAndPolicyRules()
{
  using namespace AE::DTSX;

  // All toggles default to false
  const TranscodeToggles defaults{};
  assert(!defaults.AnyEnabled());

  TranscodeContext ctx{};
  ctx.hasActiveStream = true;
  ctx.passthroughEnabled = true;
  ctx.dtshdPassthroughEnabled = true;
  ctx.sinkSupportsDtsHdMa = true;
  ctx.libraryReady = true;
  ctx.sampleRate = 48000;
  ctx.channels = 10;
  ctx.sourceCodecId = kCodecAvs3a;

  // Default OFF -> never transcodes
  assert(!ShouldTranscodeToDTSX(ctx));

  // Enable AV3A toggle -> transcodes AV3A, but NOT DTS:X P2 or FLAC
  ctx.toggles.av3a = true;
  TrackCategory cat = TrackCategory::NONE;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::AV3A);

  // Raw passthrough always takes precedence
  ctx.isRawPassthrough = true;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.isRawPassthrough = false;

  // Missing library blocks transcoding even if toggle was forced in XML
  ctx.libraryReady = false;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.libraryReady = true;

  // > 48 kHz hi-res stays native PCM
  ctx.sampleRate = 96000;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.sampleRate = 44100;
  assert(ShouldTranscodeToDTSX(ctx));

  // Test remaining 5 categories independently
  ctx.toggles = {};
  ctx.sourceCodecId = kCodecDtsxP2;
  ctx.channels = 8;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.toggles.dtsxP2 = true;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::DTSX_P2);

  ctx.toggles = {};
  ctx.sourceCodecId = kCodecFlac;
  ctx.channels = 6;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.toggles.multichannel = true;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::MULTICHANNEL);

  // 2.0 stereo non-passthrough uses its own dedicated toggle
  ctx.channels = 2;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.toggles.stereo = true;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::STEREO);

  // Dolby fallback (TrueHD / E-AC-3 / AC-3 when decoded because passthrough unavailable)
  ctx.toggles = {};
  ctx.sourceCodecId = kCodecTrueHd;
  ctx.channels = 8;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.toggles.fromDolby = true;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::DOLBY);
  ctx.sourceCodecId = kCodecEac3;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::DOLBY);
  ctx.sourceCodecId = kCodecAc3;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::DOLBY);

  // DTS fallback
  ctx.toggles = {};
  ctx.sourceCodecId = kCodecDts;
  ctx.channels = 6;
  assert(!ShouldTranscodeToDTSX(ctx));
  ctx.toggles.fromDts = true;
  assert(ShouldTranscodeToDTSX(ctx, &cat) && cat == TrackCategory::DTS);

  // GUI sound / unknown codecId == 0 -> never transcoded
  ctx.toggles = {true, true, true, true, true, true};
  ctx.sourceCodecId = 0;
  assert(!ShouldTranscodeToDTSX(ctx));
}

void TestSpeakerPlaneMappings()
{
  using namespace AE::DTSX;

  const AEChannel ch20[] = {AE_CH_FL, AE_CH_FR};
  const auto m20 = MapChannelsToDTSXPlanes(ch20, 2);
  assert(m20.valid && !m20.hasHeight && m20.spkrMask == 0x00000006u);
  assert(m20.channelToBitPlane[0] == 1 && m20.channelToBitPlane[1] == 2);

  const AEChannel ch51Back[] = {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR};
  const auto m51b = MapChannelsToDTSXPlanes(ch51Back, 6);
  assert(m51b.valid && !m51b.hasHeight && m51b.spkrMask == 0x0000003fu);

  const AEChannel ch51Side[] = {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR};
  const auto m51s = MapChannelsToDTSXPlanes(ch51Side, 6);
  assert(m51s.valid && !m51s.hasHeight && m51s.spkrMask == 0x0000003fu);

  const AEChannel ch71[] = {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE,
                            AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR};
  const auto m71 = MapChannelsToDTSXPlanes(ch71, 8);
  assert(m71.valid && !m71.hasHeight && m71.spkrMask == 0x000007a7u);

  const AEChannel ch514[] = {AE_CH_FL,  AE_CH_FR,  AE_CH_FC,  AE_CH_LFE, AE_CH_BL,
                             AE_CH_BR,  AE_CH_TFL, AE_CH_TFR, AE_CH_TBL, AE_CH_TBR};
  const auto m514 = MapChannelsToDTSXPlanes(ch514, 10);
  assert(m514.valid && m514.hasHeight && m514.spkrMask == 0x0180a03fu);

  const AEChannel ch714[] = {AE_CH_FL,  AE_CH_FR,  AE_CH_FC,  AE_CH_LFE, AE_CH_BL,  AE_CH_BR,
                             AE_CH_SL,  AE_CH_SR,  AE_CH_TFL, AE_CH_TFR, AE_CH_TBL, AE_CH_TBR};
  const auto m714 = MapChannelsToDTSXPlanes(ch714, 12);
  assert(m714.valid && m714.hasHeight && m714.spkrMask == 0x0180a7a7u);
}

} // namespace

int main(int argc, char** argv)
{
  TestLibraryGate();
  TestCategoryAndPolicyRules();
  TestSpeakerPlaneMappings();

  if (argc >= 3)
  {
    assert(AE::DTSX::ValidateLibrary(argv[1]) == AE::DTSX::LibraryStatus::OK);
    assert(AE::DTSX::ValidateLibrary(argv[2]) == AE::DTSX::LibraryStatus::NOT_AARCH64_ELF);
  }

  std::printf("dtsx_transcode_policy_test: ALL PASSED\n");
  return 0;
}
