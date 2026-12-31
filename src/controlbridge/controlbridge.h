// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "modularity/imodulesetup.h"
#include <QString>
namespace au::control {
class ControlBridgeModule final : public muse::modularity::IModuleSetup {
  public:
    static QString startupProfile();
    std::string moduleName() const override { return "controlbridge"; }
    muse::modularity::IContextSetup* newContext(const muse::modularity::ContextPtr& ctx) const override;
};
} // namespace au::control
