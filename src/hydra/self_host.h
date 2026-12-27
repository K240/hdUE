#pragma once
#include "hdue/backend.hpp"
#include <memory>
// For programs that know nothing of Unreal, such as husk. With HDUE_PROJECT
// set, the first delegate starts Unreal on its own thread; it then lives as
// long as the process. Does nothing where a host already runs Unreal.
void HdUESelfHostStart(const std::shared_ptr<hdue::Backend>& backend);
// One Unreal frame, from Execute. False where another host runs Unreal.
bool HdUESelfHostTick();
