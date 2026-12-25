// SPDX-License-Identifier: GPL-2.0-or-later
// Host-side unit tests for DVConverter + DVDualMode DisplayPort coexistence helpers.

#include "DVConverter.h"
#include "DVDualMode.h"

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>

using namespace KODI::WINDOWING::GBM;

namespace
{

uint64_t Val(DV_DUAL_MODE::Adaptor a)
{
  return static_cast<uint64_t>(a);
}

uint64_t Val(DV_CONVERTER::Verdict v)
{
  return static_cast<uint64_t>(v);
}

void TestHdmiConnector()
{
  const auto conv = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, false, Val(DV_CONVERTER::Verdict::NONE));
  const auto dual = DV_DUAL_MODE::Decide(false, Val(DV_DUAL_MODE::Adaptor::NONE));

  assert(!conv.applies);
  assert(!dual.applies);
  assert(DV_DUAL_MODE::KernelOffered(conv.applies, conv.offered, dual));
  assert(!DV_DUAL_MODE::IsActivePcon(std::nullopt, std::nullopt));
  assert(!DV_DUAL_MODE::HasPassiveAdaptor(dual, std::nullopt));
}

void TestPassiveDpPlusPlusOnAmd()
{
  // AMD with passive HDMI DP++ adaptor: dual.offered == true, converter == NONE
  const std::optional<uint64_t> dualVal = Val(DV_DUAL_MODE::Adaptor::HDMI);
  const std::optional<uint64_t> convVal = Val(DV_CONVERTER::Verdict::NONE);
  const auto conv = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, true, convVal);
  const auto dual = DV_DUAL_MODE::Decide(true, dualVal);

  assert(conv.applies && !conv.offered);
  assert(dual.applies && dual.offered);
  assert(DV_DUAL_MODE::KernelOffered(conv.applies, conv.offered, dual));
  assert(!DV_DUAL_MODE::IsActivePcon(dualVal, convVal));
  assert(DV_DUAL_MODE::HasPassiveAdaptor(dual, dualVal));
  assert(DV_DUAL_MODE::Way(dualVal).find("passive dual-mode adaptor") != std::string_view::npos);

  // Even if converter property were somehow non-zero on passive DP++ HDMI, passive wins
  assert(!DV_DUAL_MODE::IsActivePcon(dualVal, Val(DV_CONVERTER::Verdict::LISTED)));

  // Passive non-HDMI DP++ (DVI / OTHER) must not offer tunnel and triggers HasPassiveAdaptor
  const std::optional<uint64_t> otherDualVal = Val(DV_DUAL_MODE::Adaptor::OTHER);
  const auto otherDual = DV_DUAL_MODE::Decide(true, otherDualVal);
  const auto listedConv = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, true, Val(DV_CONVERTER::Verdict::LISTED));
  assert(otherDual.applies && !otherDual.offered);
  assert(DV_DUAL_MODE::HasPassiveAdaptor(otherDual, otherDualVal));
  // Note: passive OTHER + unlisted/listed active is a physical contradiction, KernelOffered still checks dual first only when dual.offered
  assert(DV_DUAL_MODE::KernelOffered(listedConv.applies, listedConv.offered, otherDual));
  // Without converter (no DVBRIDGE_DV_CONVERTER property), OTHER refuses
  assert(!DV_DUAL_MODE::KernelOffered(false, false, otherDual));
}

void TestActivePconWithDualModeNone()
{
  // Both DVBRIDGE_DUAL_MODE (NONE) and DVBRIDGE_DV_CONVERTER (LISTED) present on AMD USB-C -> HDMI PCON
  const std::optional<uint64_t> dualVal = Val(DV_DUAL_MODE::Adaptor::NONE);
  const std::optional<uint64_t> listedVal = Val(DV_CONVERTER::Verdict::LISTED);
  const std::optional<uint64_t> unlistedVal = Val(DV_CONVERTER::Verdict::UNLISTED);

  const auto dual = DV_DUAL_MODE::Decide(true, dualVal);
  assert(dual.applies && !dual.offered);
  assert(!DV_DUAL_MODE::HasPassiveAdaptor(dual, dualVal));

  // Listed PCON + AUTO -> offered via converter, even though dual.offered == false
  const auto convListed = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, true, listedVal);
  assert(convListed.applies && convListed.offered);
  assert(DV_DUAL_MODE::KernelOffered(convListed.applies, convListed.offered, dual));
  assert(DV_DUAL_MODE::IsActivePcon(dualVal, listedVal));

  // Listed PCON + setting OFF -> refused by converter
  const auto convOff = DV_CONVERTER::Decide(DV_CONVERTER::Use::OFF, true, listedVal);
  assert(convOff.applies && !convOff.offered);
  assert(std::string(convOff.code) == "converteroff");
  assert(!DV_DUAL_MODE::KernelOffered(convOff.applies, convOff.offered, dual));

  // Unlisted PCON + AUTO -> refused; ON -> offered
  const auto convUnlistedAuto = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, true, unlistedVal);
  assert(convUnlistedAuto.applies && !convUnlistedAuto.offered);
  assert(std::string(convUnlistedAuto.code) == "converterunlisted");
  assert(!DV_DUAL_MODE::KernelOffered(convUnlistedAuto.applies, convUnlistedAuto.offered, dual));
  assert(DV_DUAL_MODE::IsActivePcon(dualVal, unlistedVal));

  const auto convUnlistedOn = DV_CONVERTER::Decide(DV_CONVERTER::Use::ON, true, unlistedVal);
  assert(convUnlistedOn.applies && convUnlistedOn.offered);
  assert(DV_DUAL_MODE::KernelOffered(convUnlistedOn.applies, convUnlistedOn.offered, dual));
}

void TestIntelActivePconWithoutDualMode()
{
  // Intel exposes DVBRIDGE_DV_CONVERTER without DVBRIDGE_DUAL_MODE
  const std::optional<uint64_t> listedVal = Val(DV_CONVERTER::Verdict::LISTED);
  const auto dual = DV_DUAL_MODE::Decide(true, std::nullopt);
  const auto conv = DV_CONVERTER::Decide(DV_CONVERTER::Use::AUTO, true, listedVal);

  assert(!dual.applies);
  assert(!DV_DUAL_MODE::HasPassiveAdaptor(dual, std::nullopt));
  assert(conv.applies && conv.offered);
  assert(DV_DUAL_MODE::KernelOffered(conv.applies, conv.offered, dual));
  assert(DV_DUAL_MODE::IsActivePcon(std::nullopt, listedVal));

  // Native DisplayPort monitor (no DP++, no PCON)
  const auto convNone = DV_CONVERTER::Decide(DV_CONVERTER::Use::ON, true, Val(DV_CONVERTER::Verdict::NONE));
  assert(convNone.applies && !convNone.offered);
  assert(!DV_DUAL_MODE::KernelOffered(convNone.applies, convNone.offered, dual));
  assert(!DV_DUAL_MODE::IsActivePcon(std::nullopt, Val(DV_CONVERTER::Verdict::NONE)));
}

} // namespace

int main()
{
  TestHdmiConnector();
  TestPassiveDpPlusPlusOnAmd();
  TestActivePconWithDualModeNone();
  TestIntelActivePconWithoutDualMode();
  return 0;
}
