// SPDX-License-Identifier: MIT
// Compile the entire inspection path with the target kernel flags even
// before the owner submission path can call it.
#include "IntelN100Gen12FrameImage.h"
template class IntelN100Gen12FrameImage<IntelN100ClientVm>;
