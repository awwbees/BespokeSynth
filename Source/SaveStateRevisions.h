/**
    bespoke synth, a software modular synthesizer
    Copyright (C) 2026 Ryan Challinor (contact: awwbees@gmail.com)

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
**/
//
//  SaveStateRevisions.h
//
//  The revisions of every save format that ends up inside a module's saved state: the global
//  save file revision, the state every module saves, and each control and shared data type
//  that writes its own revision number. Two builds that agree on all of these (plus the module
//  and effect revisions from ModuleFactory and EffectFactory) can read each other's state.
//

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace SaveStateRevisions
{
   //(format name, revision) pairs, in a fixed order. when a class gains a kSaveStateRev, add it here
   std::vector<std::pair<std::string, int>> GetFormatRevisions();
}
