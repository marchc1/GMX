#pragma once

#include "tier1/interface.h"

/// Fills in tier2's and tier3's globals from the modules' factories, the first that has each
void ConnectSdkGlobals(CreateInterfaceFn* factories, int count);
