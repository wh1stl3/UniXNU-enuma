// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NATIVE_UFS_VERSION_DIAGNOSTIC_H
#define NATIVE_UFS_VERSION_DIAGNOSTIC_H
#include <stdint.h>

// A single bounded sample, independent of the reuse admission/capture path.
// The caller is responsible for admission, mappings, logging and termination.
namespace UfsVersionDiagnostic {
enum class Register { Gdsc, Axi, Ahb, Aggregate, Version, Revision };
enum class Outcome { Unknown, AndroidMajor2Condition };
enum class Stop { Profile, Read, Power, Clock, Version, Complete };
struct Result {
  Outcome outcome=Outcome::Unknown;
  Stop stop=Stop::Profile;
  uint32_t values[6]={};
  unsigned readMask=0;
  uint32_t revision_raw=0, major_field=0;
};

// Reader receives only an enum naming one of six fixed sites, not an address.
// Failure injection models software failure only, not recovery from bus aborts.
template<class Reader> static Result sample(bool admitted, Reader &reader)
{
  Result result;
  if (!admitted) return result;
  const Register sites[6]={Register::Gdsc,Register::Axi,Register::Ahb,
                           Register::Aggregate,Register::Version,Register::Revision};
  for (unsigned i=0;i<6;++i) {
    uint32_t value=0;
    if (!reader(sites[i],value)) { result.stop=Stop::Read; return result; }
    result.values[i]=value;
    result.readMask|=1U<<i;
    if (i==0 && !(value & 0x80000000U)) { result.stop=Stop::Power; return result; }
    if (i>=1 && i<=3 && (!(value & 1U) || (value & 0x80000000U))) {
      result.stop=Stop::Clock; return result;
    }
    if (i==4 && value!=0x300U) { result.stop=Stop::Version; return result; }
  }
  result.revision_raw=result.values[5];
  result.major_field=(result.revision_raw>>28)&15U;
  if (result.revision_raw!=0 && result.revision_raw!=UINT32_MAX && result.major_field==2)
    result.outcome=Outcome::AndroidMajor2Condition;
  result.stop=Stop::Complete;
  return result;
}
}
#endif
