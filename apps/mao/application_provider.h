// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include <string>

namespace crossdesk::mao {

using Json = nlohmann::json;
using MaoApplicationProvider = std::function<Json(const std::string& application_id,
                                                  const std::string& tool,
                                                  const Json& input)>;

/** Install the trusted in-process provider before starting the host loop. */
void InstallMaoApplicationProvider(MaoApplicationProvider provider);

}  // namespace crossdesk::mao
