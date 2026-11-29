// SPDX-License-Identifier: MIT
// Extracted/adapted ONLY pure expressions from ArmSmmu4KStreams.c lines 8-12,
// 48-49, UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241.
// Fixed legacy mode: remove EXIDS/general-width branches; report, do not admit.
// No global()/scan() I/O, lock, kit initialization or write callback imported.
//
// Copyright (c) 2026 ArmSmmu4K contributors
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
#ifndef UFS_VISIBLE_ROUTE_FIELDS_H
#define UFS_VISIBLE_ROUTE_FIELDS_H
#include <stdint.h>
namespace UfsVisibleRoutes {
static inline bool legacyValid(uint32_t smr) { return !!(smr&(UINT32_C(1)<<31)); }
static inline bool legacyMatch(uint32_t id,uint32_t mask,uint32_t sid) {
  return !((sid^id)&~mask&0x7fffu);
}
}
#endif
