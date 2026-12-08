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

#include "plug-in-entry-point.h"

YaPlugInEntryPoint::ConstructArgs::ConstructArgs() noexcept {}

YaPlugInEntryPoint::ConstructArgs::ConstructArgs(
    [[maybe_unused]] Steinberg::IPtr<Steinberg::FUnknown> object) noexcept
#if VSTBRIDGE_ARA_HOST
    : supported(Steinberg::FUnknownPtr<ARA::IPlugInEntryPoint>(object))
#endif
{
}

YaPlugInEntryPoint::YaPlugInEntryPoint(ConstructArgs&& args) noexcept
    : arguments_(std::move(args)) {}

YaPlugInEntryPoint2::ConstructArgs::ConstructArgs() noexcept {}

YaPlugInEntryPoint2::ConstructArgs::ConstructArgs(
    [[maybe_unused]] Steinberg::IPtr<Steinberg::FUnknown> object) noexcept
#if VSTBRIDGE_ARA_HOST
    : supported(Steinberg::FUnknownPtr<ARA::IPlugInEntryPoint2>(object))
#endif
{
}

YaPlugInEntryPoint2::YaPlugInEntryPoint2(ConstructArgs&& args) noexcept
    : arguments_(std::move(args)) {}
