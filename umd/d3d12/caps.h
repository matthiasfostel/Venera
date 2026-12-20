// SPDX-License-Identifier: MIT
#pragma once

#include "wdk.h"

namespace venera::umd {

// Answers from `device`, the engine's (engine.h). `ddi_0076`: the runtime is Windows 10's, which knows shader models
// through 6.5 only.
HRESULT get_caps(ID3D12Device* device, const D3D12DDIARG_GETCAPS& args, bool ddi_0076);

} // namespace venera::umd
