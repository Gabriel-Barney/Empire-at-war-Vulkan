#pragma once

#include <span>
#include <string>

// UTF-8 arguments after "ab_tool capture". Emits one JSON line per saved frame, in capture order.
int ab_capture(std::span<const std::string> args);
