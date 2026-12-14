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
//  BespokeSyncVersion.cpp
//

#include "BespokeSyncVersion.h"

#include "EffectFactory.h"
#include "IAudioEffect.h"
#include "IDrawableModule.h"
#include "ModularSynth.h"
#include "ModuleFactory.h"
#include "SaveStateRevisions.h"
#include "Scale.h"
#include "Transport.h"
#include "VersionInfo.h"

using namespace BespokeSyncNet;

namespace
{
   const std::string kModulePrefix = "module:";
   const std::string kEffectPrefix = "effect:";
   const std::string kFormatPrefix = "format:";

   std::string HashManifest(const BespokeSyncVersion::Manifest& manifest)
   {
      //FNV-1a: only needs to tell manifests apart, not resist tampering
      uint64_t hash = 14695981039346656037ull;
      auto add = [&hash](const std::string& text)
      {
         for (unsigned char c : text)
         {
            hash ^= c;
            hash *= 1099511628211ull;
         }
      };
      for (const auto& entry : manifest)
         add(entry.first + "=" + std::to_string(entry.second) + "\n");
      return juce::String::toHexString((juce::int64)hash).paddedLeft('0', 16).substring(0, 8).toStdString();
   }

   //"module:sampleplayer" -> "sampleplayer", "format:floatslider" -> "floatslider (control/data format)"
   std::string Label(const std::string& key)
   {
      if (key.rfind(kModulePrefix, 0) == 0)
         return key.substr(kModulePrefix.size());
      if (key.rfind(kEffectPrefix, 0) == 0)
         return key.substr(kEffectPrefix.size()) + " (effect)";
      if (key.rfind(kFormatPrefix, 0) == 0)
         return key.substr(kFormatPrefix.size()) + " (save format)";
      return key;
   }

   std::string JoinLabels(const std::vector<std::string>& keys)
   {
      const size_t kMaxListed = 6;
      std::string ret;
      for (size_t i = 0; i < keys.size() && i < kMaxListed; ++i)
      {
         if (i > 0)
            ret += ", ";
         ret += Label(keys[i]);
      }
      if (keys.size() > kMaxListed)
         ret += " and " + std::to_string(keys.size() - kMaxListed) + " more";
      return ret;
   }
}

std::string BespokeSyncVersion::BuildInfo::Describe() const
{
   return mVersion + " " + mGitHash + " (" + mCommitDate + ")";
}

const BespokeSyncVersion::Manifest& BespokeSyncVersion::GetLocalManifest()
{
   static Manifest sManifest;
   if (sManifest.empty())
   {
      for (const auto& format : SaveStateRevisions::GetFormatRevisions())
         sManifest[kFormatPrefix + format.first] = format.second;
      ModuleFactory* moduleFactory = TheSynth->GetModuleFactory();
      for (const auto& type : moduleFactory->GetModuleTypes())
         sManifest[kModulePrefix + type] = moduleFactory->GetModuleSaveStateRev(type);
      //the singletons are created by ModularSynth directly, not by the factory
      sManifest[kModulePrefix + "scale"] = Scale::kModuleSaveStateRev;
      sManifest[kModulePrefix + "transport"] = Transport::kModuleSaveStateRev;
      EffectFactory* effectFactory = TheSynth->GetEffectFactory();
      for (const auto& type : effectFactory->GetSpawnableEffects())
         sManifest[kEffectPrefix + type] = effectFactory->GetEffectSaveStateRev(type);
   }
   return sManifest;
}

const BespokeSyncVersion::BuildInfo& BespokeSyncVersion::GetLocalBuildInfo()
{
   static BuildInfo sInfo;
   if (sInfo.mVersion.empty())
   {
      sInfo.mVersion = Bespoke::VERSION;
      sInfo.mGitHash = Bespoke::GIT_HASH;
      sInfo.mGitBranch = Bespoke::GIT_BRANCH;
      sInfo.mCommitDate = Bespoke::GIT_COMMIT_DATE;
      sInfo.mPlatform = juce::SystemStats::getOperatingSystemName().toStdString();
      sInfo.mManifestHash = HashManifest(GetLocalManifest());
   }
   return sInfo;
}

void BespokeSyncVersion::Write(Writer& writer, const BuildInfo& info)
{
   writer.String(info.mVersion).String(info.mGitHash).String(info.mGitBranch).String(info.mCommitDate).String(info.mPlatform).String(info.mManifestHash);
}

BespokeSyncVersion::BuildInfo BespokeSyncVersion::ReadBuildInfo(Reader& reader)
{
   BuildInfo info;
   info.mVersion = reader.String();
   info.mGitHash = reader.String();
   info.mGitBranch = reader.String();
   info.mCommitDate = reader.String();
   info.mPlatform = reader.String();
   info.mManifestHash = reader.String();
   return info;
}

void BespokeSyncVersion::Write(Writer& writer, const Manifest& manifest)
{
   writer.Int((int)manifest.size());
   for (const auto& entry : manifest)
      writer.String(entry.first).Int(entry.second);
}

BespokeSyncVersion::Manifest BespokeSyncVersion::ReadManifest(Reader& reader)
{
   Manifest manifest;
   int count = reader.Int();
   for (int i = 0; i < count && !reader.Failed(); ++i)
   {
      std::string key = reader.String();
      manifest[key] = reader.Int();
   }
   return manifest;
}

void BespokeSyncVersion::Write(Writer& writer, const std::set<std::string>& keys)
{
   writer.Int((int)keys.size());
   for (const auto& key : keys)
      writer.String(key);
}

std::set<std::string> BespokeSyncVersion::ReadKeys(Reader& reader)
{
   std::set<std::string> keys;
   int count = reader.Int();
   for (int i = 0; i < count && !reader.Failed(); ++i)
      keys.insert(reader.String());
   return keys;
}

std::set<std::string> BespokeSyncVersion::GetSessionKeys()
{
   std::set<std::string> keys;
   std::vector<IDrawableModule*> modules;
   TheSynth->GetAllModules(modules);
   for (auto* module : modules)
   {
      if (module->GetTypeName() != "")
         keys.insert(kModulePrefix + module->GetTypeName());
      for (auto* child : module->GetChildren())
      {
         if (auto* effect = dynamic_cast<IAudioEffect*>(child))
            keys.insert(kEffectPrefix + effect->GetType());
      }
   }
   return keys;
}

BespokeSyncVersion::JoinReport BespokeSyncVersion::CompareForJoin(const Manifest& hostManifest, const Manifest& mine, const std::set<std::string>& sessionKeys)
{
   std::vector<std::string> missingUsed, newerUsed, newerFormats, olderUsed, missingUnused, newerUnused, olderUnused, onlyMine;

   for (const auto& entry : hostManifest)
   {
      const std::string& key = entry.first;
      bool isFormat = key.rfind(kFormatPrefix, 0) == 0;
      bool used = isFormat || sessionKeys.count(key) > 0; //every session uses the control and data formats
      auto local = mine.find(key);
      if (local == mine.end())
      {
         (used ? missingUsed : missingUnused).push_back(key);
      }
      else if (entry.second > local->second)
      {
         if (isFormat)
            newerFormats.push_back(key);
         else
            (used ? newerUsed : newerUnused).push_back(key);
      }
      else if (entry.second < local->second)
      {
         (used ? olderUsed : olderUnused).push_back(key);
      }
   }
   for (const auto& entry : mine)
   {
      if (hostManifest.count(entry.first) == 0)
         onlyMine.push_back(entry.first);
   }

   JoinReport report;
   if (!newerFormats.empty())
      report.mProblems.push_back("the host saves newer formats than you can read: " + JoinLabels(newerFormats) + ". modules that use them may load wrong or not at all");
   if (!missingUsed.empty())
      report.mProblems.push_back("this session uses modules your version doesn't have: " + JoinLabels(missingUsed));
   if (!newerUsed.empty())
      report.mProblems.push_back("these modules were saved by a newer version and won't load for you: " + JoinLabels(newerUsed));
   if (!olderUsed.empty())
      report.mWarnings.push_back("you have a newer version of: " + JoinLabels(olderUsed) + ". changes you make to them may not reach the others");
   if (!missingUnused.empty() || !newerUnused.empty())
   {
      std::vector<std::string> keys = missingUnused;
      keys.insert(keys.end(), newerUnused.begin(), newerUnused.end());
      report.mWarnings.push_back("the host has newer or extra modules that aren't in the session yet: " + JoinLabels(keys));
   }
   if (!onlyMine.empty())
      report.mWarnings.push_back("you have modules the host doesn't: " + JoinLabels(onlyMine) + ". don't add them, others won't get them");
   if (!olderUnused.empty() && report.mWarnings.empty() && report.mProblems.empty())
      report.mWarnings.push_back("you have newer versions of some modules that aren't in the session: " + JoinLabels(olderUnused));
   return report;
}
