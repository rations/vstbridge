// vstbridge: a Wine VST/CLAP plugin bridge
// Copyright (C) 2026 rations
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <ARAVST3.h>

#include "../../ara.h"
#include "../../common.h"
#include "../base.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"

/**
 * Wraps around `ARA::IPlugInEntryPoint`, the interface an ARA plugin's
 * component uses to bind to an ARA document controller. The ARA calls
 * themselves go over the ARA channel, see `communication/ara.h`.
 *
 * The Wine side only reports this interface when it can host ARA plugins, and
 * the native side hides it again when ARA is disabled for the plugin.
 */
class YaPlugInEntryPoint : public ARA::IPlugInEntryPoint {
   public:
    struct ConstructArgs {
        ConstructArgs() noexcept;

        /**
         * Check whether an existing implementation implements
         * `ARA::IPlugInEntryPoint` and read arguments from it.
         */
        ConstructArgs(Steinberg::IPtr<Steinberg::FUnknown> object) noexcept;

        bool supported = false;

        template <typename S>
        void serialize(S& s) {
            s.value1b(supported);
        }
    };

    YaPlugInEntryPoint(ConstructArgs&& args) noexcept;

    virtual ~YaPlugInEntryPoint() noexcept = default;

    inline bool supported() const noexcept { return arguments_.supported; }

    /**
     * Hide this interface, for when ARA is disabled.
     */
    inline void disable() noexcept { arguments_.supported = false; }

    virtual const ARA::ARAFactory* PLUGIN_API getFactory() override = 0;
    virtual const ARA::ARAPlugInExtensionInstance* PLUGIN_API
    bindToDocumentController(
        ARA::ARADocumentControllerRef documentControllerRef) override = 0;

   protected:
    ConstructArgs arguments_;
};

/**
 * Wraps around `ARA::IPlugInEntryPoint2`.
 *
 * @see YaPlugInEntryPoint
 */
class YaPlugInEntryPoint2 : public ARA::IPlugInEntryPoint2 {
   public:
    struct ConstructArgs {
        ConstructArgs() noexcept;

        /**
         * Check whether an existing implementation implements
         * `ARA::IPlugInEntryPoint2` and read arguments from it.
         */
        ConstructArgs(Steinberg::IPtr<Steinberg::FUnknown> object) noexcept;

        bool supported = false;

        template <typename S>
        void serialize(S& s) {
            s.value1b(supported);
        }
    };

    YaPlugInEntryPoint2(ConstructArgs&& args) noexcept;

    virtual ~YaPlugInEntryPoint2() noexcept = default;

    inline bool supported() const noexcept { return arguments_.supported; }

    /**
     * Hide this interface, for when ARA is disabled.
     */
    inline void disable() noexcept { arguments_.supported = false; }

    virtual const ARA::ARAPlugInExtensionInstance* PLUGIN_API
    bindToDocumentControllerWithRoles(
        ARA::ARADocumentControllerRef documentControllerRef,
        ARA::ARAPlugInInstanceRoleFlags knownRoles,
        ARA::ARAPlugInInstanceRoleFlags assignedRoles) override = 0;

   protected:
    ConstructArgs arguments_;
};

#pragma GCC diagnostic pop
