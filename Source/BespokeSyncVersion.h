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
//  BespokeSyncVersion.h
//
//  What build each peer runs, and whether their save formats match. The format manifest lists
//  the save state revision of every module type, effect type, control and shared data format;
//  two builds with the same manifest can read each other's state, whatever commit they're from.
//

#pragma once

#include "BespokeSyncNet.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace BespokeSyncVersion
{
   using Manifest = std::map<std::string, int>; //"module:sampler" -> 3, "format:floatslider" -> 6, ...

   struct BuildInfo
   {
      std::string mVersion;
      std::string mGitHash;
      std::string mGitBranch;
      std::string mCommitDate;
      std::string mPlatform;
      std::string mManifestHash;

      std::string Describe() const; //"1.3.0 4de9f9b (2026-12-12)"
   };

   //this build. call after the module and effect factories exist
   const BuildInfo& GetLocalBuildInfo();
   const Manifest& GetLocalManifest();

   void Write(BespokeSyncNet::Writer& writer, const BuildInfo& info);
   BuildInfo ReadBuildInfo(BespokeSyncNet::Reader& reader);
   void Write(BespokeSyncNet::Writer& writer, const Manifest& manifest);
   Manifest ReadManifest(BespokeSyncNet::Reader& reader);
   void Write(BespokeSyncNet::Writer& writer, const std::set<std::string>& keys);
   std::set<std::string> ReadKeys(BespokeSyncNet::Reader& reader);

   //the manifest keys of the module and effect types in the current session
   std::set<std::string> GetSessionKeys();

   struct JoinReport
   {
      std::vector<std::string> mProblems; //things that won't load for the joiner
      std::vector<std::string> mWarnings; //differences that might matter later
      bool IsSevere() const { return !mProblems.empty(); }
      bool IsEmpty() const { return mProblems.empty() && mWarnings.empty(); }
   };

   //what goes wrong if we (mine) join a session (sessionKeys) hosted on a build with hostManifest
   JoinReport CompareForJoin(const Manifest& hostManifest, const Manifest& mine, const std::set<std::string>& sessionKeys);
}
