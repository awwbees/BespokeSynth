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
//  BespokeSyncSession.cpp
//

#include "BespokeSyncSession.h"
#include "BespokeSyncHooks.h"
#include "BespokeSync.h"
#include "ModularSynth.h"
#include "ModuleContainer.h"
#include "IDrawableModule.h"
#include "IUIControl.h"
#include "IModulator.h"
#include "ClickButton.h"
#include "UIGrid.h"
#include "PatchCableSource.h"
#include "PatchCable.h"
#include "MidiController.h"
#include "MidiDevice.h"
#include "Transport.h"
#include "FileStream.h"
#include "ofxJSONElement.h"
#include "SynthGlobals.h"

#include "juce_audio_devices/juce_audio_devices.h"

using namespace BespokeSyncNet;

std::atomic<bool> BespokeSyncHooks::gSessionActive{ false };
thread_local int BespokeSyncHooks::tUserInputDepth = 0;
thread_local int BespokeSyncHooks::tApplyingRemoteDepth = 0;

std::unique_ptr<BespokeSyncSession> BespokeSyncSession::sInstance;

namespace
{
   constexpr double kPingIntervalFastMs = 200;
   constexpr double kPingIntervalMs = 1000;
   constexpr int kFastPings = 10;
   constexpr size_t kMaxClockSamples = 30;
   constexpr double kAnchorIntervalMs = 50;
   constexpr double kCursorIntervalMs = 33;
   constexpr int kCableScanInterval = 2;
   constexpr int kSaveDataScanInterval = 10;

   double NowMs()
   {
      return juce::Time::getMillisecondCounterHiRes();
   }

   IDrawableModule* FindModuleQuiet(const std::string& path)
   {
      if (path.empty())
         return nullptr;
      try
      {
         return TheSynth->FindModule(path, false);
      }
      catch (...)
      {
         return nullptr;
      }
   }

   IUIControl* FindControlQuiet(const std::string& path)
   {
      size_t split = path.rfind('~');
      if (split == std::string::npos)
         return nullptr;
      IDrawableModule* module = FindModuleQuiet(path.substr(0, split));
      if (module == nullptr)
         return nullptr;
      std::string controlName = path.substr(split + 1);
      try
      {
         IUIControl* control = module->FindUIControl(controlName.c_str(), false);
         if (control == nullptr)
         {
            module->OnUIControlRequested(controlName.c_str()); //some modules create controls on demand (e.g. plugin parameters)
            control = module->FindUIControl(controlName.c_str(), false);
         }
         return control;
      }
      catch (...)
      {
         return nullptr;
      }
   }

   double GetOutputLatencyMs()
   {
      if (juce::AudioIODevice* device = TheSynth->GetAudioDeviceManager().getCurrentAudioDevice())
      {
         double sampleRate = device->getCurrentSampleRate();
         if (sampleRate > 0)
            return 1000.0 * (device->getCurrentBufferSizeSamples() + device->getOutputLatencyInSamples()) / sampleRate;
      }
      return 0;
   }

   void ParseAddress(const std::string& address, int defaultPort, std::string& host, int& port)
   {
      host = juce::String(address).trim().toStdString();
      port = defaultPort;
      //"host:port", but leave bare ipv6 addresses alone
      size_t colon = host.rfind(':');
      if (colon != std::string::npos && host.find(':') == colon)
      {
         int parsedPort = juce::String(host.substr(colon + 1)).getIntValue();
         if (parsedPort > 0)
            port = parsedPort;
         host = host.substr(0, colon);
      }
   }
}

//////////////////////////////////////////////////////////////////////////
// hooks

void BespokeSyncHooks::OnControlSetImpl(IUIControl* control)
{
   if (auto* session = BespokeSyncSession::Get())
      session->OnControlSet(control);
}

void BespokeSyncHooks::OnButtonClickedImpl(ClickButton* button)
{
   if (auto* session = BespokeSyncSession::Get())
      session->OnButtonClicked(button);
}

void BespokeSyncHooks::MarkModuleDirtyImpl(IDrawableModule* module)
{
   if (auto* session = BespokeSyncSession::Get())
      session->MarkModuleDirty(module);
}

void BespokeSyncHooks::OnMidiNoteImpl(MidiController* controller, const MidiNote& note)
{
   if (auto* session = BespokeSyncSession::Get())
      session->OnMidiNote(controller, note);
}

void BespokeSyncHooks::OnModuleStateReplacedImpl(IDrawableModule* module)
{
   if (auto* session = BespokeSyncSession::Get())
      session->OnModuleStateReplaced(module);
}

//////////////////////////////////////////////////////////////////////////

BespokeSyncSession* BespokeSyncSession::GetOrCreate()
{
   if (sInstance == nullptr)
      sInstance.reset(new BespokeSyncSession());
   return sInstance.get();
}

void BespokeSyncSession::Destroy()
{
   if (sInstance != nullptr)
      sInstance->Shutdown();
   sInstance.reset();
}

BespokeSyncSession::BespokeSyncSession()
{
   mUsername = LoadSavedUsername();
   if (mUsername.empty())
      mUsername = GetDefaultUsername();
   StartListening();
}

BespokeSyncSession::~BespokeSyncSession()
{
   Shutdown();
}

namespace
{
   juce::File GetSavedUsernameFile()
   {
      return juce::File(ofToDataPath("internal/bespokesync_username.txt"));
   }
}

//static
std::string BespokeSyncSession::LoadSavedUsername()
{
   juce::File file = GetSavedUsernameFile();
   if (!file.existsAsFile())
      return "";
   return file.loadFileAsString().trim().substring(0, 64).toStdString();
}

//static
void BespokeSyncSession::SaveUsername(const std::string& name)
{
   juce::File file = GetSavedUsernameFile();
   if (name.empty())
   {
      file.deleteFile();
      return;
   }
   file.getParentDirectory().createDirectory();
   file.replaceWithText(name);
}

//static
std::string BespokeSyncSession::GetDefaultUsername()
{
#if BESPOKE_IOS
   //iOS reports "mobile" as the user and "localhost" as the host name, and apps can only read the
   //user-assigned device name with a special entitlement. use the device type ("iPhone17,1" -> "iPhone")
   std::string device = juce::SystemStats::getDeviceDescription().upToFirstOccurrenceOf(",", false, false).trimCharactersAtEnd("0123456789").toStdString();
   if (!device.empty())
      return device;
#endif
   std::string name = juce::SystemStats::getLogonName().trim().toStdString();
   if (name.empty())
      name = juce::SystemStats::getFullUserName().trim().toStdString();
   if (name.empty() || name == "root" || name == "mobile")
      name = juce::SystemStats::getComputerName().trim().toStdString();
   if (name.empty() || name == "localhost")
      name = juce::IPAddress::getLocalAddress().toString().toStdString();
   return name;
}

//static
ofColor BespokeSyncSession::GetPeerColor(int peerId)
{
   static const ofColor kColors[] = {
      ofColor(255, 120, 80),
      ofColor(80, 200, 255),
      ofColor(140, 255, 100),
      ofColor(255, 220, 60),
      ofColor(220, 120, 255),
      ofColor(255, 110, 180),
      ofColor(90, 255, 210),
      ofColor(255, 170, 60)
   };
   return kColors[(size_t)std::max(peerId, 0) % (sizeof(kColors) / sizeof(kColors[0]))];
}

//static
bool BespokeSyncSession::IsBespokeSyncModule(IDrawableModule* module)
{
   return dynamic_cast<BespokeSync*>(module) != nullptr;
}

void BespokeSyncSession::SetUsername(const std::string& name)
{
   std::string trimmed = juce::String(name).trim().toStdString();
   SaveUsername(trimmed); //an empty name goes back to the default from then on
   if (trimmed.empty())
      trimmed = GetDefaultUsername();
   if (trimmed == mUsername)
      return;
   mUsername = trimmed;

   if (mRole == Role::Host)
      BroadcastPeerList();
   else if (mHostConnection != nullptr)
      SendToHost(MsgType::SetUsername, Writer().String(mUsername).Finish());
}

void BespokeSyncSession::SetPort(int port)
{
   if (port == mPort)
      return;
   mPort = port;
   if (mRole == Role::Host)
   {
      StopListening();
      StartListening();
   }
}

void BespokeSyncSession::StartListening()
{
   mListenFailed = !mListener.Start(mPort);
   SetRole(Role::Host);
   BroadcastPeerList();
}

void BespokeSyncSession::StopListening()
{
   mListener.Stop();
   mPendingClients.clear();
}

void BespokeSyncSession::Connect(const std::string& address)
{
   if (address.empty())
      return;
   if (!mClients.empty())
   {
      mStatusMessage = "others are connected to you. disconnect them before joining another session";
      return;
   }
   if (mRole == Role::Connecting || mRole == Role::Joining || mRole == Role::Client)
      Disconnect();

   std::string host;
   int port;
   ParseAddress(address, mPort, host, port);
   if (host.empty())
      return;

   mConnectAddress = host + ":" + std::to_string(port);
   mStatusMessage = "";
   ClearJoinState();
   SetRole(Role::Connecting);
   mConnector.Start(host, port);
}

void BespokeSyncSession::Disconnect()
{
   if (mRole == Role::Host)
   {
      for (auto& client : mClients)
         client->Close();
      mClients.clear();
      for (auto& client : mPendingClients)
         client->Close();
      mPendingClients.clear();
      mPeerBuilds.clear();
      mPeerManifests.clear();
      BroadcastPeerList();
      return;
   }

   mConnector.Cancel();
   if (mHostConnection != nullptr)
      mHostConnection->Close();
   mHostConnection.reset();
   mOutstandingOps.clear();
   mDeferredOps.clear();
   ClearJoinState();
   {
      std::lock_guard<std::mutex> lock(mCursorMutex);
      mRemoteCursors.clear();
   }
   mClockValid = false;
   mClockSamples.clear();
   mMyPeerId = 0;
   StartListening();
}

//the size the resize corner sets, for modules that have one. a minimized module reports its
//minimized size, so its size isn't tracked until it's expanded again
bool BespokeSyncSession::GetSyncedSize(IDrawableModule* module, ofVec2f& size)
{
   if (!module->IsResizable() || module->Minimized())
      return false;
   float width, height;
   module->GetModuleDimensions(width, height);
   size.set(width, height);
   return true;
}

void BespokeSyncSession::FinishJoin(const juce::MemoryBlock& fullSession)
{
   ApplyFullSession(fullSession);
   SetRole(Role::Client);
   std::vector<Message> deferred = std::move(mDeferredOps);
   mDeferredOps.clear();
   for (auto& op : deferred)
      HandleClientMessage(op);
}

void BespokeSyncSession::ConfirmJoin()
{
   if (!mAwaitingJoinDecision || mRole != Role::Joining)
      return;
   mAwaitingJoinDecision = false;
   mJoinNeedsConfirm = false;
   for (const auto& problem : mJoinReport.mProblems)
      TheSynth->LogEvent("bespokesync: " + problem, kLogEventType_Warning);
   for (const auto& warning : mJoinReport.mWarnings)
      TheSynth->LogEvent("bespokesync: " + warning, kLogEventType_Warning);
   juce::MemoryBlock fullSession = std::move(mPendingFullSession);
   mPendingFullSession.reset();
   FinishJoin(fullSession);
}

void BespokeSyncSession::CancelJoin()
{
   if (!mAwaitingJoinDecision)
      return;
   Disconnect();
   mStatusMessage = "join cancelled, your patch is unchanged";
}

void BespokeSyncSession::ClearJoinState()
{
   mJoinReport = BespokeSyncVersion::JoinReport();
   mJoinNeedsConfirm = false;
   mAwaitingJoinDecision = false;
   mPendingFullSession.reset();
}

void BespokeSyncSession::Shutdown()
{
   BespokeSyncHooks::gSessionActive = false;
   mConnector.Cancel();
   StopListening();
   for (auto& client : mClients)
      client->Close();
   mClients.clear();
   if (mHostConnection != nullptr)
      mHostConnection->Close();
   mHostConnection.reset();
   mRole = Role::Idle;
   {
      std::lock_guard<std::mutex> lock(mCursorMutex);
      mRemoteCursors.clear();
   }
   {
      std::lock_guard<std::mutex> lock(mPendingMutex);
      mDirtyModules.clear();
      mPendingEvents.clear();
      mReplacedStateModules.clear();
   }
   mKnownModules.clear();
   mBaselined = false;
}

void BespokeSyncSession::SetRole(Role role)
{
   mRole = role;
}

std::string BespokeSyncSession::GetStatus() const
{
   if (!mStatusMessage.empty())
      return mStatusMessage;
   switch (mRole.load())
   {
      case Role::Idle:
         return "offline";
      case Role::Host:
         if (mListenFailed)
            return "port " + std::to_string(mPort) + " is in use, others can't join you";
         return mClients.empty() ? "waiting for others to join" : "hosting";
      case Role::Connecting:
         return "connecting to " + mConnectAddress + "...";
      case Role::Joining:
         if (mAwaitingJoinDecision)
            return "the host's version differs from yours";
         return "receiving session from " + mConnectAddress + "...";
      case Role::Client:
         return "joined " + mConnectAddress;
   }
   return "";
}

std::vector<BespokeSyncSession::PeerInfo> BespokeSyncSession::GetPeers() const
{
   std::lock_guard<std::mutex> lock(mPeerMutex);
   return mPeers;
}

void BespokeSyncSession::UpdateInterfaceAddresses() const
{
   double now = juce::Time::getMillisecondCounterHiRes();
   if (mInterfaceAddressesTime > 0 && now - mInterfaceAddressesTime < 2000)
      return;
   mInterfaceAddressesTime = now;

   mTailscaleAddress = BespokeSyncNet::FindTailscaleAddress();
   mLocalAddress = "127.0.0.1";
   juce::Array<juce::IPAddress> addresses;
   juce::IPAddress::findAllAddresses(addresses, false);
   for (const auto& address : addresses)
   {
      if (address == juce::IPAddress::local() || address.isNull() || address.toString().toStdString() == mTailscaleAddress)
         continue;
      mLocalAddress = address.toString().toStdString();
      break;
   }
}

std::string BespokeSyncSession::GetLocalAddress() const
{
   std::lock_guard<std::mutex> lock(mInterfaceAddressesMutex);
   UpdateInterfaceAddresses();
   return mLocalAddress;
}

std::string BespokeSyncSession::GetTailscaleAddress() const
{
   std::lock_guard<std::mutex> lock(mInterfaceAddressesMutex);
   UpdateInterfaceAddresses();
   return mTailscaleAddress;
}

//////////////////////////////////////////////////////////////////////////
// connections

void BespokeSyncSession::AcceptConnections()
{
   for (auto& connection : mListener.TakeNewConnections())
   {
      connection->SetAnswerPings(true);
      mPendingClients.push_back(std::move(connection));
   }
}

void BespokeSyncSession::ProcessConnector()
{
   if (mRole != Role::Connecting)
      return;

   std::string error;
   bool finished = false;
   std::unique_ptr<Connection> connection = mConnector.TakeResult(error, finished);
   if (!finished)
      return;

   if (connection == nullptr)
   {
      mStatusMessage = error;
      StartListening();
      return;
   }

   //a client can't host, everyone should join the host directly
   StopListening();
   mHostConnection = std::move(connection);
   mStatusMessage = "";
   mPingsSent = 0;
   mLastPingMs = 0;
   mClockSamples.clear();
   mClockValid = false;
   SetRole(Role::Joining);
   Writer hello;
   hello.Int(kProtocolVersion).String(mUsername);
   BespokeSyncVersion::Write(hello, BespokeSyncVersion::GetLocalBuildInfo());
   BespokeSyncVersion::Write(hello, BespokeSyncVersion::GetLocalManifest());
   SendToHost(MsgType::Hello, hello.Finish());
}

void BespokeSyncSession::RemoveDeadConnections()
{
   if (mHostConnection != nullptr && !mHostConnection->IsAlive())
   {
      bool wasJoined = (mRole == Role::Client || mRole == Role::Joining);
      Disconnect();
      if (wasJoined && mStatusMessage.empty())
         TheSynth->LogEvent("bespokesync: lost connection to host", kLogEventType_Warning);
   }

   bool removedAny = false;
   for (auto it = mClients.begin(); it != mClients.end();)
   {
      if (!(*it)->IsAlive())
      {
         int peerId = (*it)->mPeerId;
         {
            std::lock_guard<std::mutex> lock(mCursorMutex);
            mRemoteCursors.erase(peerId);
         }
         mPeerBuilds.erase(peerId);
         mPeerManifests.erase(peerId);
         it = mClients.erase(it);
         removedAny = true;
      }
      else
      {
         ++it;
      }
   }
   for (auto it = mPendingClients.begin(); it != mPendingClients.end();)
   {
      if (!(*it)->IsAlive())
         it = mPendingClients.erase(it);
      else
         ++it;
   }

   if (removedAny)
      BroadcastPeerList();
}

void BespokeSyncSession::BroadcastPeerList()
{
   if (mRole != Role::Host)
      return;

   std::vector<PeerInfo> peers;
   PeerInfo me;
   me.mId = 0;
   me.mName = mUsername;
   me.mAddress = GetLocalAddress();
   me.mIsHost = true;
   me.mIsMe = true;
   me.mBuild = BespokeSyncVersion::GetLocalBuildInfo();
   peers.push_back(me);
   for (auto& client : mClients)
   {
      PeerInfo info;
      info.mId = client->mPeerId;
      info.mName = client->mUsername;
      info.mAddress = client->GetRemoteAddress();
      info.mBuild = mPeerBuilds[client->mPeerId];
      peers.push_back(info);
   }

   {
      std::lock_guard<std::mutex> lock(mPeerMutex);
      mPeers = peers;
   }

   {
      std::lock_guard<std::mutex> lock(mCursorMutex);
      for (auto& cursor : mRemoteCursors)
      {
         for (const auto& peer : peers)
         {
            if (peer.mId == cursor.first)
               cursor.second.mName = peer.mName;
         }
      }
   }

   if (mClients.empty())
      return;

   Writer writer;
   writer.Int((int)peers.size());
   for (const auto& peer : peers)
   {
      writer.Int(peer.mId);
      writer.String(peer.mName);
      writer.String(peer.mAddress);
      writer.Bool(peer.mIsHost);
      BespokeSyncVersion::Write(writer, peer.mBuild);
   }
   SendToClients(MsgType::PeerList, writer.Finish());
}

//////////////////////////////////////////////////////////////////////////
// messaging

void BespokeSyncSession::SendToHost(MsgType type, const juce::MemoryBlock& payload)
{
   if (mHostConnection != nullptr)
      mHostConnection->Send(type, payload);
}

void BespokeSyncSession::SendToClients(MsgType type, const juce::MemoryBlock& payload, Connection* except)
{
   for (auto& client : mClients)
   {
      if (client.get() != except && client->mJoined)
         client->Send(type, payload);
   }
}

void BespokeSyncSession::SendOp(MsgType type, const juce::MemoryBlock& payload, const std::string& key)
{
   if (mRole == Role::Host)
   {
      SendToClients(type, payload);
   }
   else if (mRole == Role::Client)
   {
      if (!key.empty())
         ++mOutstandingOps[key];
      SendToHost(type, payload);
   }
}

//static
bool BespokeSyncSession::IsKeyedOp(MsgType type)
{
   switch (type)
   {
      case MsgType::ControlState:
      case MsgType::ModulePosition:
      case MsgType::CableState:
      case MsgType::SaveData:
      case MsgType::ModuleSnapshotData:
         return true;
      default:
         return false;
   }
}

//static
std::string BespokeSyncSession::GetOpKey(MsgType type, const juce::MemoryBlock& payload)
{
   Reader reader(payload);
   reader.Int(); //origin
   std::string path = reader.String();
   switch (type)
   {
      case MsgType::ControlState:
         return "c:" + path;
      case MsgType::ModulePosition:
         return "p:" + path;
      case MsgType::CableState:
         return "w:" + path + "#" + std::to_string(reader.Int());
      case MsgType::SaveData:
         return "s:" + path;
      case MsgType::ModuleSnapshotData:
         return "n:" + path;
      default:
         return "";
   }
}

void BespokeSyncSession::HandleHostMessage(Connection* connection, Message& message)
{
   if (!connection->mJoined)
   {
      if (message.mType != MsgType::Hello)
         return;
      Reader reader(message.mPayload);
      int version = reader.Int();
      std::string username = reader.String();
      if (version != kProtocolVersion)
      {
         connection->Send(MsgType::Reject, Writer().String("version mismatch: host uses bespokesync protocol " + std::to_string(kProtocolVersion) + ", you use " + std::to_string(version)).Finish());
         connection->Close();
         return;
      }

      BespokeSyncVersion::BuildInfo build = BespokeSyncVersion::ReadBuildInfo(reader);
      BespokeSyncVersion::Manifest manifest = BespokeSyncVersion::ReadManifest(reader);

      bool firstClient = mClients.empty();

      connection->mPeerId = mNextPeerId++;
      connection->mUsername = username.empty() ? connection->GetRemoteAddress() : username;
      mPeerBuilds[connection->mPeerId] = build;
      mPeerManifests[connection->mPeerId] = manifest;

      //the joiner compares against our formats before it replaces its patch with ours
      Writer welcome;
      welcome.Int(connection->mPeerId);
      BespokeSyncVersion::Write(welcome, BespokeSyncVersion::GetLocalBuildInfo());
      BespokeSyncVersion::Write(welcome, BespokeSyncVersion::GetLocalManifest());
      BespokeSyncVersion::Write(welcome, BespokeSyncVersion::GetSessionKeys());
      connection->Send(MsgType::Welcome, welcome.Finish());
      SendFullSession(connection);
      connection->mJoined = true;

      for (auto it = mPendingClients.begin(); it != mPendingClients.end(); ++it)
      {
         if (it->get() == connection)
         {
            mClients.push_back(std::move(*it));
            mPendingClients.erase(it);
            break;
         }
      }

      if (firstClient || !mBaselined)
         Rebaseline(true);

      BroadcastPeerList();
      mStatusMessage = "";
      TheSynth->LogEvent("bespokesync: " + connection->mUsername + " joined", kLogEventType_Verbose);
      if (build.mManifestHash != BespokeSyncVersion::GetLocalBuildInfo().mManifestHash)
         TheSynth->LogEvent("bespokesync: " + connection->mUsername + " runs a version with different save formats (" + build.Describe() + "), some modules may not sync", kLogEventType_Warning);
      return;
   }

   switch (message.mType)
   {
      case MsgType::SetUsername:
      {
         Reader reader(message.mPayload);
         std::string name = reader.String();
         if (!name.empty())
            connection->mUsername = name;
         BroadcastPeerList();
         break;
      }
      case MsgType::Cursor:
      {
         Reader reader(message.mPayload);
         reader.Int(); //peer id, we know who it is from the connection
         float x = reader.Float();
         float y = reader.Float();
         bool visible = reader.Bool();
         {
            std::lock_guard<std::mutex> lock(mCursorMutex);
            RemoteCursor& cursor = mRemoteCursors[connection->mPeerId];
            if (cursor.mPeerId == -1)
               cursor.mDrawPos.set(x, y);
            cursor.mPeerId = connection->mPeerId;
            cursor.mName = connection->mUsername;
            cursor.mPos.set(x, y);
            cursor.mVisible = visible;
            cursor.mLastUpdateMs = NowMs();
         }
         SendToClients(MsgType::Cursor, Writer().Int(connection->mPeerId).Float(x).Float(y).Bool(visible).Finish(), connection);
         break;
      }
      case MsgType::Ping:
      case MsgType::Pong:
      case MsgType::Anchor:
         break;
      default:
         if (ApplyOp(message.mType, message.mPayload, connection->mPeerId))
         {
            //keyed ops go back to the sender too, so that everyone settles on the order the host saw
            SendToClients(message.mType, message.mPayload, IsKeyedOp(message.mType) ? nullptr : connection);
         }
         break;
   }
}

void BespokeSyncSession::HandleClientMessage(Message& message)
{
   switch (message.mType)
   {
      case MsgType::Welcome:
      {
         Reader reader(message.mPayload);
         mMyPeerId = reader.Int();
         BespokeSyncVersion::BuildInfo hostBuild = BespokeSyncVersion::ReadBuildInfo(reader);
         BespokeSyncVersion::Manifest hostManifest = BespokeSyncVersion::ReadManifest(reader);
         std::set<std::string> sessionKeys = BespokeSyncVersion::ReadKeys(reader);
         if (hostBuild.mManifestHash != BespokeSyncVersion::GetLocalBuildInfo().mManifestHash)
         {
            mJoinReport = BespokeSyncVersion::CompareForJoin(hostManifest, BespokeSyncVersion::GetLocalManifest(), sessionKeys);
            mJoinNeedsConfirm = mJoinReport.IsSevere();
            ofLog() << "bespokesync: host runs " << hostBuild.Describe() << " on " << hostBuild.mPlatform << ", you run " << BespokeSyncVersion::GetLocalBuildInfo().Describe();
            for (const auto& problem : mJoinReport.mProblems)
               ofLog() << "bespokesync: problem: " << problem;
            for (const auto& warning : mJoinReport.mWarnings)
            {
               ofLog() << "bespokesync: warning: " << warning;
               if (!mJoinNeedsConfirm)
                  TheSynth->LogEvent("bespokesync: " + warning, kLogEventType_Warning);
            }
         }
         break;
      }
      case MsgType::Reject:
      {
         Reader reader(message.mPayload);
         std::string reason = reader.String();
         Disconnect();
         mStatusMessage = "join refused: " + reason;
         break;
      }
      case MsgType::PeerList:
      {
         Reader reader(message.mPayload);
         int count = reader.Int();
         std::vector<PeerInfo> peers;
         for (int i = 0; i < count && !reader.Failed(); ++i)
         {
            PeerInfo info;
            info.mId = reader.Int();
            info.mName = reader.String();
            info.mAddress = reader.String();
            info.mIsHost = reader.Bool();
            info.mBuild = BespokeSyncVersion::ReadBuildInfo(reader);
            info.mIsMe = (info.mId == mMyPeerId);
            if (info.mIsHost && info.mAddress == "")
               info.mAddress = mConnectAddress;
            peers.push_back(info);
         }
         {
            std::lock_guard<std::mutex> lock(mPeerMutex);
            mPeers = peers;
         }
         std::lock_guard<std::mutex> lock(mCursorMutex);
         for (auto it = mRemoteCursors.begin(); it != mRemoteCursors.end();)
         {
            bool found = false;
            for (const auto& peer : peers)
            {
               if (peer.mId == it->first)
               {
                  it->second.mName = peer.mName;
                  found = true;
               }
            }
            if (found)
               ++it;
            else
               it = mRemoteCursors.erase(it);
         }
         break;
      }
      case MsgType::FullSession:
      {
         Reader reader(message.mPayload);
         juce::MemoryBlock blob = reader.Blob();
         if (mJoinNeedsConfirm)
         {
            //keep our patch until the user has seen what won't work. ops that arrive meanwhile wait in mDeferredOps
            mPendingFullSession = std::move(blob);
            mAwaitingJoinDecision = true;
            break;
         }
         FinishJoin(blob);
         break;
      }
      case MsgType::Pong:
      {
         Reader reader(message.mPayload);
         double sentMs = reader.Double();
         double hostReceivedMs = reader.Double();
         double roundTrip = message.mReceivedMs - sentMs;
         if (roundTrip < 0 || roundTrip > 10000)
            break;
         double offset = hostReceivedMs - (sentMs + roundTrip * .5);
         mClockSamples.push_back({ roundTrip, offset });
         if (mClockSamples.size() > kMaxClockSamples)
            mClockSamples.erase(mClockSamples.begin());
         const ClockSample* best = &mClockSamples[0];
         for (const auto& sample : mClockSamples)
         {
            if (sample.mRoundTripMs < best->mRoundTripMs)
               best = &sample;
         }
         mClockOffsetMs = best->mOffsetMs;
         mBestRoundTripMs = best->mRoundTripMs;
         if (mClockSamples.size() >= 3)
            mClockValid = true;
         break;
      }
      case MsgType::Anchor:
      {
         Reader reader(message.mPayload);
         Anchor anchor;
         anchor.mHostMs = reader.Double();
         anchor.mMeasure = reader.Double();
         anchor.mMsPerBar = reader.Double();
         anchor.mTempo = reader.Float();
         anchor.mValid = !reader.Failed() && anchor.mMsPerBar > 0;
         std::lock_guard<std::mutex> lock(mAnchorMutex);
         mRemoteAnchor = anchor;
         break;
      }
      case MsgType::Cursor:
      {
         Reader reader(message.mPayload);
         int peerId = reader.Int();
         float x = reader.Float();
         float y = reader.Float();
         bool visible = reader.Bool();
         if (peerId == mMyPeerId)
            break;
         std::string name;
         for (const auto& peer : GetPeers())
         {
            if (peer.mId == peerId)
               name = peer.mName;
         }
         std::lock_guard<std::mutex> lock(mCursorMutex);
         RemoteCursor& cursor = mRemoteCursors[peerId];
         if (cursor.mPeerId == -1)
            cursor.mDrawPos.set(x, y);
         cursor.mPeerId = peerId;
         cursor.mName = name;
         cursor.mPos.set(x, y);
         cursor.mVisible = visible;
         cursor.mLastUpdateMs = NowMs();
         break;
      }
      default:
      {
         if (mRole == Role::Joining)
         {
            mDeferredOps.push_back(std::move(message));
            break;
         }
         if (mRole != Role::Client)
            break;

         Reader reader(message.mPayload);
         int origin = reader.Int();
         if (IsKeyedOp(message.mType) && origin == mMyPeerId)
         {
            //the host echoing back our own change. if we've changed it again since, a newer echo is still on its way
            std::string key = GetOpKey(message.mType, message.mPayload);
            auto it = mOutstandingOps.find(key);
            if (it != mOutstandingOps.end())
            {
               --it->second;
               if (it->second > 0)
                  break;
               mOutstandingOps.erase(it);
            }
         }
         ApplyOp(message.mType, message.mPayload, origin);
         break;
      }
   }
}

//////////////////////////////////////////////////////////////////////////
// main loop

void BespokeSyncSession::Poll()
{
   ++mPollCount;

   if (mRole == Role::Idle)
      return;

   ProcessConnector();
   if (mRole == Role::Host && mListener.IsListening())
      AcceptConnections();

   bool active = (mRole == Role::Host && !mClients.empty()) || mRole == Role::Client;
   BespokeSyncHooks::gSessionActive = active;

   //send our own changes first, so that what we apply from others below isn't mistaken for local changes
   if (active && mBaselined && !TheSynth->IsLoadingState())
      ScanLocalChanges();

   bool appliedRemote = false;
   if (mHostConnection != nullptr)
   {
      Message message;
      while (mHostConnection != nullptr && mHostConnection->PopIncoming(message))
      {
         if (BespokeSyncNet::IsOrdered(message.mType))
            appliedRemote = true;
         HandleClientMessage(message);
      }
   }
   if (mRole == Role::Host)
   {
      //handshakes can move connections from pending to clients, so iterate over raw pointers
      std::vector<Connection*> connections;
      for (auto& client : mClients)
         connections.push_back(client.get());
      for (auto& client : mPendingClients)
         connections.push_back(client.get());
      for (auto* connection : connections)
      {
         Message message;
         while (connection->IsAlive() && connection->PopIncoming(message))
         {
            if (BespokeSyncNet::IsOrdered(message.mType))
               appliedRemote = true;
            HandleHostMessage(connection, message);
         }
      }
   }

   active = (mRole == Role::Host && !mClients.empty()) || mRole == Role::Client;
   if (appliedRemote && active && mBaselined)
      Rebaseline(false); //absorb side effects of what we just applied, so they don't get sent back out

   RemoveDeadConnections();

   active = (mRole == Role::Host && !mClients.empty()) || mRole == Role::Client;
   BespokeSyncHooks::gSessionActive = active;
   if (!active)
      mBaselined = false;

   UpdateClock();
   SendCursor();
}

//////////////////////////////////////////////////////////////////////////
// joining

void BespokeSyncSession::SendFullSession(Connection* connection)
{
   juce::MemoryBlock blob;
   {
      BespokeSync::sHideFromSave = true;
      blob = TheSynth->SaveStateToMemory();
      BespokeSync::sHideFromSave = false;
   }
   connection->Send(MsgType::FullSession, Writer().Blob(blob).Finish());
}

void BespokeSyncSession::ApplyFullSession(const juce::MemoryBlock& blob)
{
   BespokeSyncHooks::ApplyingRemoteScope applying;

   //keep our own bespokesync module(s) through the load
   struct KeptModule
   {
      ofxJSONElement mLayout;
      juce::MemoryBlock mState;
   };
   std::vector<KeptModule> kept;
   for (auto* module : TheSynth->GetRootContainer()->GetModules())
   {
      if (IsBespokeSyncModule(module))
      {
         KeptModule keep;
         module->SaveLayoutBase(keep.mLayout);
         FileStreamOut out(keep.mState, false);
         module->SaveState(out);
         kept.push_back(std::move(keep));
      }
   }

   ofVec2f drawOffset = TheSynth->GetDrawOffset();
   float drawScale = gDrawScale;

   {
      std::lock_guard<std::mutex> lock(mPendingMutex);
      mDirtyModules.clear();
      mReplacedStateModules.clear();
      mPendingEvents.clear();
   }
   mKnownModules.clear();

   mReplacingSession = true;
   TheSynth->LoadStateFromMemory(blob);

   for (auto& keep : kept)
   {
      keep.mLayout["name"] = GetUniqueName(keep.mLayout["name"].asString(), TheSynth->GetRootContainer()->GetModules());
      IDrawableModule* module = TheSynth->CreateModule(keep.mLayout);
      if (module == nullptr)
         continue;
      TheSynth->AddDynamicModule(module);
      TheSynth->SetUpModule(module, keep.mLayout);
      module->Init();
      FileStreamIn in(keep.mState);
      try
      {
         module->LoadState(in, module->LoadModuleSaveStateRev(in));
      }
      catch (...)
      {
      }
   }
   mReplacingSession = false;

   gDrawScale = drawScale;
   TheSynth->GetDrawOffset() = drawOffset;

   {
      std::lock_guard<std::mutex> lock(mPendingMutex);
      mDirtyModules.clear();
      mReplacedStateModules.clear();
      mPendingEvents.clear();
   }
   Rebaseline(true);
}

//////////////////////////////////////////////////////////////////////////
// change detection

bool BespokeSyncSession::ShouldTrackModule(IDrawableModule* module) const
{
   return module != nullptr && !module->IsDeleted() && module->IsSaveable() && !IsBespokeSyncModule(module);
}

void BespokeSyncSession::CollectTrackedModules(ModuleContainer* container, std::vector<IDrawableModule*>& out)
{
   for (auto* module : container->GetModules())
   {
      if (!ShouldTrackModule(module))
         continue;
      out.push_back(module);
      if (module->GetContainer() != nullptr)
         CollectTrackedModules(module->GetContainer(), out);
   }
}

void BespokeSyncSession::CollectAllModules(std::vector<IDrawableModule*>& out)
{
   std::vector<IDrawableModule*> tracked;
   CollectTrackedModules(TheSynth->GetRootContainer(), tracked);
   std::function<void(IDrawableModule*)> addWithChildren = [&](IDrawableModule* module)
   {
      out.push_back(module);
      for (auto* child : module->GetChildren())
         addWithChildren(child);
   };
   for (auto* module : tracked)
      addWithChildren(module);
}

std::string BespokeSyncSession::ContainerPath(IDrawableModule* module) const
{
   ModuleContainer* container = module->GetOwningContainer();
   if (container == nullptr || container->GetOwner() == nullptr)
      return "";
   return container->GetOwner()->Path(true);
}

bool BespokeSyncSession::ShouldSyncControl(IUIControl* control) const
{
   if (control == nullptr || !control->GetShouldSaveState())
      return false;
   if (dynamic_cast<ClickButton*>(control) != nullptr)
      return false; //buttons are replicated as presses
   IModulator* modulator = control->GetModulator();
   if (modulator != nullptr && modulator->Active())
      return false; //modulation runs on every peer
   return true;
}

//static
bool BespokeSyncSession::IsLocalOnlyControl(IDrawableModule* module, IUIControl* control)
{
   //hardware selections stay with each machine
   std::string type = module->GetTypeName();
   std::string name = control->Name();
   if ((type == "input" || type == "output") && name == "ch")
      return true;
   if ((type == "midiclockin" || type == "midiclockout" || type == "controlsurface") && name == "device")
      return true;
   return false;
}

//static
bool BespokeSyncSession::IsLocalOnlySaveData(IDrawableModule* module, const std::string& property)
{
   return property == "devicein" || property == "deviceout" || property == "device";
}

//static
juce::MemoryBlock BespokeSyncSession::CaptureControl(IUIControl* control)
{
   juce::MemoryBlock block;
   {
      FileStreamOut out(block, false);
      control->SaveState(out);
   }
   return block;
}

//static
juce::MemoryBlock BespokeSyncSession::CaptureSnapshotData(IDrawableModule* module)
{
   juce::MemoryBlock block;
   {
      FileStreamOut out(block, false);
      module->SaveSnapshotData(out, -1);
   }
   return block;
}

//static
std::string BespokeSyncSession::CaptureSaveData(IDrawableModule* module)
{
   ofxJSONElement json;
   module->GetSaveData().Save(json);
   for (const auto* save : module->GetSaveData().GetSavedValues())
   {
      if (IsLocalOnlySaveData(module, save->mProperty))
         json.removeMember(save->mProperty);
   }
   return json.getRawString(false);
}

//static
std::string BespokeSyncSession::CaptureCables(PatchCableSource* source)
{
   std::string ret;
   for (auto* cable : source->GetPatchCables())
   {
      IClickable* target = cable->GetTarget();
      ret += (target ? target->Path(true) : std::string()) + "\n";
   }
   return ret;
}

//static
juce::MemoryBlock BespokeSyncSession::CaptureCableState(PatchCableSource* source)
{
   juce::MemoryBlock block;
   {
      FileStreamOut out(block, false);
      source->SaveState(out);
   }
   return block;
}

//static
std::string BespokeSyncSession::ChildrenSignature(IDrawableModule* module)
{
   std::string ret;
   for (auto* child : module->GetChildren())
      ret += std::string(child->Name()) + "\n";
   return ret;
}

void BespokeSyncSession::BaselineModuleControls(IDrawableModule* module)
{
   std::set<IUIControl*> controls;
   for (auto* control : module->GetUIControls())
      controls.insert(control);
   for (auto* grid : module->GetUIGrids())
      controls.insert(grid);
   for (auto* control : controls)
   {
      if (ShouldSyncControl(control))
         mControlBaseline[control->Path(true)] = CaptureControl(control);
   }

   std::function<void(IDrawableModule*)> baselineRest = [&](IDrawableModule* m)
   {
      std::string path = m->Path(true);
      if (m->ShouldSerializeForSnapshot())
         mSnapshotDataBaseline[path] = CaptureSnapshotData(m);
      mSaveDataBaseline[path] = CaptureSaveData(m);
      mChildrenBaseline[path] = ChildrenSignature(m);
      auto sources = m->GetPatchCableSources();
      for (size_t i = 0; i < sources.size(); ++i)
         mCableBaseline[path + "#" + std::to_string(i)] = CaptureCables(sources[i]);
      for (auto* child : m->GetChildren())
         baselineRest(child);
   };
   baselineRest(module);
}

void BespokeSyncSession::Rebaseline(bool includeControls)
{
   std::vector<IDrawableModule*> tracked;
   CollectTrackedModules(TheSynth->GetRootContainer(), tracked);

   if (includeControls)
   {
      mControlBaseline.clear();
      mSnapshotDataBaseline.clear();
      mSaveDataBaseline.clear();
      mChildrenBaseline.clear();
      mCableBaseline.clear();
   }

   std::map<IDrawableModule*, ModuleRecord> known;
   for (auto* module : tracked)
   {
      ModuleRecord record;
      record.mPath = module->Path(true);
      record.mContainerPath = ContainerPath(module);
      record.mPosition = module->GetPosition(true);
      record.mMinimized = module->Minimized();
      GetSyncedSize(module, record.mSize);
      known[module] = record;
      if (includeControls)
         BaselineModuleControls(module);
   }
   mKnownModules = std::move(known);

   if (!includeControls)
   {
      //cables can change as a side effect of applying ops (deleting a module removes cables into it, etc)
      std::vector<IDrawableModule*> all;
      CollectAllModules(all);
      for (auto* module : all)
      {
         std::string path = module->Path(true);
         auto sources = module->GetPatchCableSources();
         for (size_t i = 0; i < sources.size(); ++i)
            mCableBaseline[path + "#" + std::to_string(i)] = CaptureCables(sources[i]);
      }
   }

   mBaselined = true;
}

juce::MemoryBlock BespokeSyncSession::BuildModuleCreate(IDrawableModule* module)
{
   IDrawableModule* owner = module->GetOwningContainer() ? module->GetOwningContainer()->GetOwner() : nullptr;
   if (owner != nullptr)
      IClickable::SetSaveContext(owner);
   UpdateTarget(module);
   ofxJSONElement layout;
   module->SaveLayoutBase(layout);
   juce::MemoryBlock state;
   {
      FileStreamOut out(state, false);
      module->SaveState(out);
   }
   if (owner != nullptr)
      IClickable::ClearSaveContext();

   Writer writer;
   writer.Int(mMyPeerId);
   writer.String(ContainerPath(module));
   writer.String(layout.getRawString(false));
   writer.Blob(state);
   return writer.Finish();
}

void BespokeSyncSession::SendModuleCreate(IDrawableModule* module)
{
   SendOp(MsgType::ModuleCreate, BuildModuleCreate(module), "");
}

void BespokeSyncSession::SendCablesTargeting(IDrawableModule* module)
{
   std::vector<IDrawableModule*> all;
   CollectAllModules(all);
   for (auto* source : all)
   {
      auto sources = source->GetPatchCableSources();
      for (size_t i = 0; i < sources.size(); ++i)
      {
         bool targetsModule = false;
         for (auto* cable : sources[i]->GetPatchCables())
         {
            IClickable* target = cable->GetTarget();
            if (target != nullptr && (target == module || target->GetModuleParent() == module))
               targetsModule = true;
         }
         if (targetsModule)
         {
            std::string path = source->Path(true);
            SendOp(MsgType::CableState, Writer().Int(mMyPeerId).String(path).Int((int)i).Blob(CaptureCableState(sources[i])).Finish(), "w:" + path + "#" + std::to_string(i));
         }
      }
   }
}

void BespokeSyncSession::DiffModule(IDrawableModule* module, std::vector<std::pair<MsgType, juce::MemoryBlock>>& ops, std::vector<std::string>& keys)
{
   std::string modulePath = module->Path(true);

   //structural change inside an effect chain: rebuild it everywhere
   if (module->GetTypeName() == "effectchain")
   {
      std::string children = ChildrenSignature(module);
      auto it = mChildrenBaseline.find(modulePath);
      if (it != mChildrenBaseline.end() && it->second != children && module->GetParent() == nullptr)
      {
         ops.push_back({ MsgType::ModuleDelete, Writer().Int(mMyPeerId).String(modulePath).Finish() });
         keys.push_back("");
         ops.push_back({ MsgType::ModuleCreate, BuildModuleCreate(module) });
         keys.push_back("");
         BaselineModuleControls(module);
         mChildrenBaseline[modulePath] = children;
         return;
      }
   }

   std::set<IUIControl*> controls;
   for (auto* control : module->GetUIControls())
      controls.insert(control);
   for (auto* grid : module->GetUIGrids())
      controls.insert(grid);

   for (auto* control : controls)
   {
      if (!ShouldSyncControl(control))
         continue;
      IDrawableModule* owner = control->GetModuleParent();
      if (owner != nullptr && IsLocalOnlyControl(owner, control))
         continue;
      std::string path = control->Path(true);
      juce::MemoryBlock state = CaptureControl(control);
      auto it = mControlBaseline.find(path);
      if (it == mControlBaseline.end() || it->second != state)
      {
         mControlBaseline[path] = state;
         ops.push_back({ MsgType::ControlState, Writer().Int(mMyPeerId).String(path).Blob(state).Finish() });
         keys.push_back("c:" + path);
      }
   }

   std::function<void(IDrawableModule*)> diffSnapshotData = [&](IDrawableModule* m)
   {
      if (m->ShouldSerializeForSnapshot())
      {
         std::string path = m->Path(true);
         juce::MemoryBlock data = CaptureSnapshotData(m);
         auto it = mSnapshotDataBaseline.find(path);
         if (it == mSnapshotDataBaseline.end() || it->second != data)
         {
            mSnapshotDataBaseline[path] = data;
            ops.push_back({ MsgType::ModuleSnapshotData, Writer().Int(mMyPeerId).String(path).Blob(data).Finish() });
            keys.push_back("n:" + path);
         }
      }
      for (auto* child : m->GetChildren())
         diffSnapshotData(child);
   };
   diffSnapshotData(module);
}

void BespokeSyncSession::ScanLocalChanges()
{
   std::vector<IDrawableModule*> tracked;
   CollectTrackedModules(TheSynth->GetRootContainer(), tracked);
   std::set<IDrawableModule*> trackedSet(tracked.begin(), tracked.end());

   //deleted, renamed, moved between containers
   std::set<IDrawableModule*> newModules;
   for (auto it = mKnownModules.begin(); it != mKnownModules.end();)
   {
      IDrawableModule* module = it->first;
      ModuleRecord& record = it->second;
      if (trackedSet.count(module) == 0)
      {
         SendOp(MsgType::ModuleDelete, Writer().Int(mMyPeerId).String(record.mPath).Finish(), "");
         it = mKnownModules.erase(it);
         continue;
      }

      std::string containerPath = ContainerPath(module);
      if (containerPath != record.mContainerPath)
      {
         SendOp(MsgType::ModuleDelete, Writer().Int(mMyPeerId).String(record.mPath).Finish(), "");
         it = mKnownModules.erase(it);
         continue;
      }

      std::string path = module->Path(true);
      if (path != record.mPath)
      {
         SendOp(MsgType::ModuleRename, Writer().Int(mMyPeerId).String(record.mPath).String(module->Name()).Finish(), "");
         record.mPath = path;
         BaselineModuleControls(module);
      }
      ++it;
   }

   for (auto* module : tracked)
   {
      if (mKnownModules.count(module) == 0)
         newModules.insert(module);
   }

   //created (tracked is ordered parents-first, so a new prefab gets sent before we'd consider its contents)
   for (auto* module : tracked)
   {
      if (newModules.count(module) == 0)
         continue;
      IDrawableModule* owner = module->GetOwningContainer() ? module->GetOwningContainer()->GetOwner() : nullptr;
      bool partOfNewParent = false;
      for (IDrawableModule* check = owner; check != nullptr; check = check->GetOwningContainer() ? check->GetOwningContainer()->GetOwner() : nullptr)
      {
         if (newModules.count(check))
            partOfNewParent = true;
      }
      if (!partOfNewParent && module->CanBeDeleted())
         SendModuleCreate(module);

      ModuleRecord record;
      record.mPath = module->Path(true);
      record.mContainerPath = ContainerPath(module);
      record.mPosition = module->GetPosition(true);
      record.mMinimized = module->Minimized();
      GetSyncedSize(module, record.mSize);
      mKnownModules[module] = record;
      BaselineModuleControls(module);
   }

   //moved and minimized
   for (auto* module : tracked)
   {
      ModuleRecord& record = mKnownModules[module];
      ofVec2f pos = module->GetPosition(true);
      bool minimized = module->Minimized();
      ofVec2f size = record.mSize;
      bool hasSize = GetSyncedSize(module, size);
      bool resized = hasSize && (std::abs(size.x - record.mSize.x) > .5f || std::abs(size.y - record.mSize.y) > .5f);
      if (pos.x != record.mPosition.x || pos.y != record.mPosition.y || minimized != record.mMinimized || resized)
      {
         record.mPosition = pos;
         record.mMinimized = minimized;
         record.mSize = size;
         SendOp(MsgType::ModulePosition, Writer().Int(mMyPeerId).String(record.mPath).Float(pos.x).Float(pos.y).Bool(minimized).Bool(hasSize).Float(size.x).Float(size.y).Finish(), "p:" + record.mPath);
      }
   }

   std::vector<IDrawableModule*> all;
   CollectAllModules(all);
   std::set<IDrawableModule*> allSet(all.begin(), all.end());

   //button presses and notes, in the order they happened
   std::set<IDrawableModule*> dirty;
   std::set<IDrawableModule*> replaced;
   std::vector<std::pair<MsgType, juce::MemoryBlock>> events;
   {
      std::lock_guard<std::mutex> lock(mPendingMutex);
      dirty.swap(mDirtyModules);
      replaced.swap(mReplacedStateModules);
      events.swap(mPendingEvents);
   }
   for (auto& event : events)
      SendOp(event.first, event.second, "");

   //the module the mouse is working on, every frame while the button is held and once more after
   static bool sWasMouseHeld = false;
   bool mouseHeld = TheSynth->IsMouseButtonHeld(0) || TheSynth->IsMouseButtonHeld(1) || TheSynth->IsMouseButtonHeld(2);
   if (mouseHeld || sWasMouseHeld)
   {
      if (IDrawableModule* clicked = TheSynth->GetLastClickedModule())
         dirty.insert(clicked);
   }
   sWasMouseHeld = mouseHeld;

   for (auto* module : replaced)
   {
      if (allSet.count(module) == 0)
         continue;
      juce::MemoryBlock state;
      {
         FileStreamOut out(state, false);
         module->SaveState(out);
      }
      SendOp(MsgType::ModuleFullState, Writer().Int(mMyPeerId).String(module->Path(true)).Blob(state).Finish(), "");
      BaselineModuleControls(module);
      dirty.erase(module);
   }

   for (auto* module : dirty)
   {
      if (allSet.count(module) == 0)
         continue;
      std::vector<std::pair<MsgType, juce::MemoryBlock>> ops;
      std::vector<std::string> keys;
      DiffModule(module, ops, keys);
      for (size_t i = 0; i < ops.size(); ++i)
         SendOp(ops[i].first, ops[i].second, keys[i]);
   }

   if (mPollCount % kCableScanInterval == 0)
   {
      for (auto* module : all)
      {
         std::string path;
         auto sources = module->GetPatchCableSources();
         for (size_t i = 0; i < sources.size(); ++i)
         {
            if (path.empty())
               path = module->Path(true);
            std::string key = path + "#" + std::to_string(i);
            std::string cables = CaptureCables(sources[i]);
            auto it = mCableBaseline.find(key);
            if (it == mCableBaseline.end() || it->second != cables)
            {
               mCableBaseline[key] = cables;
               SendOp(MsgType::CableState, Writer().Int(mMyPeerId).String(path).Int((int)i).Blob(CaptureCableState(sources[i])).Finish(), "w:" + key);
            }
         }
      }
   }

   if (mPollCount % kSaveDataScanInterval == 0)
   {
      for (auto* module : tracked)
      {
         std::string path = mKnownModules[module].mPath;
         std::string saveData = CaptureSaveData(module);
         auto it = mSaveDataBaseline.find(path);
         if (it == mSaveDataBaseline.end() || it->second != saveData)
         {
            mSaveDataBaseline[path] = saveData;
            SendOp(MsgType::SaveData, Writer().Int(mMyPeerId).String(path).String(saveData).Finish(), "s:" + path);
         }
      }
   }
}

//////////////////////////////////////////////////////////////////////////
// applying

bool BespokeSyncSession::ApplyOp(MsgType type, const juce::MemoryBlock& payload, int originPeer)
{
   BespokeSyncHooks::ApplyingRemoteScope applying;
   Reader reader(payload);
   reader.Int(); //origin

   try
   {
      switch (type)
      {
         case MsgType::ModuleCreate:
            ApplyModuleCreate(payload);
            return true;
         case MsgType::ModuleDelete:
            ApplyModuleDelete(reader.String());
            return true;
         case MsgType::ModuleRename:
         {
            std::string path = reader.String();
            std::string newName = reader.String();
            ApplyModuleRename(path, newName);
            return true;
         }
         case MsgType::ControlState:
         {
            std::string path = reader.String();
            juce::MemoryBlock state = reader.Blob();
            IUIControl* control = FindControlQuiet(path);
            if (control != nullptr)
            {
               FileStreamIn in(state);
               control->LoadState(in, true);
               mControlBaseline[path] = CaptureControl(control);
            }
            return true;
         }
         case MsgType::ModulePosition:
         {
            std::string path = reader.String();
            float x = reader.Float();
            float y = reader.Float();
            bool minimized = reader.Bool();
            bool hasSize = reader.Bool();
            float width = reader.Float();
            float height = reader.Float();
            IDrawableModule* module = FindModuleQuiet(path);
            if (module != nullptr)
            {
               module->SetPosition(x, y);
               if (minimized != module->Minimized())
                  module->SetMinimized(minimized);
               if (hasSize && module->IsResizable())
               {
                  //same as dragging the resize corner, see ModularSynth::MouseDragged()
                  ofVec2f minimum = module->GetMinimumDimensions();
                  module->Resize(MAX(width, minimum.x), MAX(height, minimum.y));
               }
               auto it = mKnownModules.find(module);
               if (it != mKnownModules.end())
               {
                  it->second.mPosition = module->GetPosition(true);
                  it->second.mMinimized = minimized;
                  GetSyncedSize(module, it->second.mSize);
               }
            }
            return true;
         }
         case MsgType::CableState:
         {
            std::string path = reader.String();
            int index = reader.Int();
            juce::MemoryBlock state = reader.Blob();
            IDrawableModule* module = FindModuleQuiet(path);
            if (module != nullptr)
            {
               auto sources = module->GetPatchCableSources();
               if (index >= 0 && index < (int)sources.size())
               {
                  FileStreamIn in(state);
                  sources[index]->LoadState(in);
                  mCableBaseline[path + "#" + std::to_string(index)] = CaptureCables(sources[index]);
               }
            }
            return true;
         }
         case MsgType::SaveData:
         {
            std::string path = reader.String();
            std::string jsonString = reader.String();
            IDrawableModule* module = FindModuleQuiet(path);
            ofxJSONElement json;
            if (module != nullptr && json.parse(jsonString))
            {
               ModuleSaveData& saveData = module->GetSaveData();
               for (auto* save : saveData.GetSavedValues())
               {
                  if (!json.isMember(save->mProperty) || IsLocalOnlySaveData(module, save->mProperty))
                     continue;
                  const auto& value = json[save->mProperty];
                  switch (save->mType)
                  {
                     case ModuleSaveData::kInt:
                        saveData.SetInt(save->mProperty, value.asInt());
                        break;
                     case ModuleSaveData::kFloat:
                        saveData.SetFloat(save->mProperty, value.asFloat());
                        break;
                     case ModuleSaveData::kBool:
                        saveData.SetBool(save->mProperty, value.asBool());
                        break;
                     case ModuleSaveData::kString:
                        saveData.SetString(save->mProperty, value.asString());
                        break;
                  }
               }
               module->SetUpFromSaveDataBase();
               mSaveDataBaseline[path] = CaptureSaveData(module);
            }
            return true;
         }
         case MsgType::ModuleSnapshotData:
         {
            std::string path = reader.String();
            juce::MemoryBlock data = reader.Blob();
            IDrawableModule* module = FindModuleQuiet(path);
            if (module != nullptr && module->ShouldSerializeForSnapshot())
            {
               FileStreamIn in(data);
               module->LoadSnapshotData(in, -1);
               mSnapshotDataBaseline[path] = CaptureSnapshotData(module);
            }
            return true;
         }
         case MsgType::ModuleFullState:
         {
            std::string path = reader.String();
            juce::MemoryBlock state = reader.Blob();
            IDrawableModule* module = FindModuleQuiet(path);
            if (module != nullptr)
            {
               {
                  ScopedMutex mutex(TheSynth->GetAudioMutex(), "bespokesync full state");
                  FileStreamIn in(state);
                  module->LoadState(in, module->LoadModuleSaveStateRev(in));
                  module->PostLoadState();
               }
               BaselineModuleControls(module);
            }
            return true;
         }
         case MsgType::ButtonPress:
         {
            std::string path = reader.String();
            ClickButton* button = dynamic_cast<ClickButton*>(FindControlQuiet(path));
            if (button != nullptr)
               button->SetValue(1, NextBufferTime(false));
            return true;
         }
         case MsgType::Note:
         {
            std::string path = reader.String();
            int pitch = reader.Int();
            float velocity = reader.Float();
            int channel = reader.Int();
            MidiController* controller = dynamic_cast<MidiController*>(FindModuleQuiet(path));
            if (controller != nullptr)
            {
               MidiNote note;
               note.mDeviceName = "bespokesync";
               note.mPitch = pitch;
               note.mVelocity = velocity;
               note.mChannel = channel;
               controller->OnMidiNote(note);
            }
            return true;
         }
         default:
            return false;
      }
   }
   catch (...)
   {
      TheSynth->LogEvent("bespokesync: error applying a change from peer " + std::to_string(originPeer), kLogEventType_Error);
   }
   return true;
}

void BespokeSyncSession::ApplyModuleCreate(juce::MemoryBlock payload)
{
   Reader reader(payload);
   reader.Int(); //origin
   std::string containerPath = reader.String();
   std::string layoutString = reader.String();
   juce::MemoryBlock state = reader.Blob();

   ofxJSONElement layout;
   if (!layout.parse(layoutString))
      return;

   ModuleContainer* container = TheSynth->GetRootContainer();
   IDrawableModule* owner = nullptr;
   if (!containerPath.empty())
   {
      owner = FindModuleQuiet(containerPath);
      container = owner ? owner->GetContainer() : nullptr;
      if (container == nullptr)
         return;
   }

   std::string name = layout["name"].asString();
   if (container->FindModule(name, false) != nullptr)
   {
      TheSynth->LogEvent("bespokesync: couldn't create \"" + name + "\", a module with that name already exists", kLogEventType_Warning);
      return;
   }

   std::lock_guard<std::recursive_mutex> renderLock(TheSynth->GetRenderLock());

   if (owner != nullptr)
      IClickable::SetLoadContext(owner);

   IDrawableModule* module = TheSynth->CreateModule(layout);
   if (module != nullptr)
   {
      ScopedMutex mutex(TheSynth->GetAudioMutex(), "bespokesync create");
      container->AddModule(module);
      TheSynth->SetUpModule(module, layout);
      module->Init();
      FileStreamIn in(state);
      try
      {
         module->LoadState(in, module->LoadModuleSaveStateRev(in));
      }
      catch (...)
      {
         TheSynth->LogEvent("bespokesync: error loading state for \"" + name + "\"", kLogEventType_Error);
      }
      module->PostLoadState();
   }

   if (owner != nullptr)
      IClickable::ClearLoadContext();

   if (module == nullptr)
      return;

   //record it and anything inside it, so we don't send them back as new
   std::vector<IDrawableModule*> added;
   added.push_back(module);
   if (module->GetContainer() != nullptr)
      CollectTrackedModules(module->GetContainer(), added);
   for (auto* addedModule : added)
   {
      ModuleRecord record;
      record.mPath = addedModule->Path(true);
      record.mContainerPath = ContainerPath(addedModule);
      record.mPosition = addedModule->GetPosition(true);
      record.mMinimized = addedModule->Minimized();
      GetSyncedSize(addedModule, record.mSize);
      mKnownModules[addedModule] = record;
      BaselineModuleControls(addedModule);
   }
}

void BespokeSyncSession::ApplyModuleDelete(const std::string& path)
{
   IDrawableModule* module = FindModuleQuiet(path);
   if (module == nullptr || !module->CanBeDeleted() || module->GetOwningContainer() == nullptr)
      return;
   std::lock_guard<std::recursive_mutex> renderLock(TheSynth->GetRenderLock());
   if (module->GetContainer() != nullptr)
   {
      std::vector<IDrawableModule*> inside;
      CollectTrackedModules(module->GetContainer(), inside);
      for (auto* insideModule : inside)
         mKnownModules.erase(insideModule);
   }
   mKnownModules.erase(module);
   module->GetOwningContainer()->DeleteModule(module);
}

void BespokeSyncSession::ApplyModuleRename(const std::string& path, const std::string& newName)
{
   IDrawableModule* module = FindModuleQuiet(path);
   if (module == nullptr || newName.empty())
      return;
   module->SetName(newName.c_str());
   auto it = mKnownModules.find(module);
   if (it != mKnownModules.end())
      it->second.mPath = module->Path(true);
   BaselineModuleControls(module);
}

//////////////////////////////////////////////////////////////////////////
// hooks

void BespokeSyncSession::OnControlSet(IUIControl* control)
{
   IDrawableModule* module = control->GetModuleParent();
   if (module != nullptr)
      MarkModuleDirty(module);
}

void BespokeSyncSession::OnButtonClicked(ClickButton* button)
{
   IDrawableModule* module = button->GetModuleParent();
   if (module == nullptr || IsBespokeSyncModule(module))
      return;
   for (IDrawableModule* check = module; check != nullptr; check = dynamic_cast<IDrawableModule*>(check->GetParent()))
   {
      if (!check->IsSaveable())
         return; //buttons on ui panels (save data panel, etc)
   }
   std::string path = button->Path(true);
   std::lock_guard<std::mutex> lock(mPendingMutex);
   mPendingEvents.push_back({ MsgType::ButtonPress, Writer().Int(mMyPeerId).String(path).Finish() });
   mDirtyModules.insert(module);
}

void BespokeSyncSession::MarkModuleDirty(IDrawableModule* module)
{
   if (IsBespokeSyncModule(module))
      return;
   std::lock_guard<std::mutex> lock(mPendingMutex);
   mDirtyModules.insert(module);
}

void BespokeSyncSession::OnMidiNote(MidiController* controller, const MidiNote& note)
{
   std::string path = controller->Path(true);
   std::lock_guard<std::mutex> lock(mPendingMutex);
   mPendingEvents.push_back({ MsgType::Note, Writer().Int(mMyPeerId).String(path).Int(note.mPitch).Float(note.mVelocity).Int(note.mChannel).Finish() });
}

void BespokeSyncSession::OnModuleStateReplaced(IDrawableModule* module)
{
   if (IsBespokeSyncModule(module))
      return;
   std::lock_guard<std::mutex> lock(mPendingMutex);
   mReplacedStateModules.insert(module);
}

//////////////////////////////////////////////////////////////////////////
// cursors

void BespokeSyncSession::SendCursor()
{
   bool active = (mRole == Role::Host && !mClients.empty()) || mRole == Role::Client;
   if (!active)
      return;

   double now = NowMs();
   if (now - mLastCursorSendMs < kCursorIntervalMs)
      return;

   ofVec2f pos(TheSynth->GetMouseX(TheSynth->GetRootContainer()), TheSynth->GetMouseY(TheSynth->GetRootContainer()));
   if (pos.x == mLastSentCursor.x && pos.y == mLastSentCursor.y)
      return;
   mLastSentCursor = pos;
   mLastCursorSendMs = now;

   juce::MemoryBlock payload = Writer().Int(mMyPeerId).Float(pos.x).Float(pos.y).Bool(true).Finish();
   if (mRole == Role::Host)
      SendToClients(MsgType::Cursor, payload);
   else
      SendToHost(MsgType::Cursor, payload);
}

void BespokeSyncSession::DrawRemoteCursors()
{
   std::lock_guard<std::mutex> lock(mCursorMutex);
   if (mRemoteCursors.empty())
      return;

   ofPushStyle();
   for (auto& entry : mRemoteCursors)
   {
      RemoteCursor& cursor = entry.second;
      if (!cursor.mVisible || cursor.mPeerId < 0)
         continue;

      //ease toward the latest position, since updates arrive less often than we draw
      cursor.mDrawPos += (cursor.mPos - cursor.mDrawPos) * .35f;

      ofColor color = GetPeerColor(cursor.mPeerId);
      ofPushMatrix();
      ofTranslate(cursor.mDrawPos.x, cursor.mDrawPos.y);
      float scale = 1.0f / std::max(gDrawScale, .01f);
      ofScale(scale, scale, scale);

      ofFill();
      ofSetColor(0, 0, 0, 160);
      ofTriangle(1, 1, 1, 18, 13, 13);
      ofSetColor(color);
      ofTriangle(0, 0, 0, 16, 11, 11);

      std::string name = cursor.mName.empty() ? ("peer " + std::to_string(cursor.mPeerId)) : cursor.mName;
      float width = GetStringWidth(name, 12) + 8;
      ofSetColor(color.r * .3f, color.g * .3f, color.b * .3f, 210);
      ofRect(4, -20, width, 16, 3);
      ofSetColor(color);
      DrawTextNormal(name, 8, -8, 12);

      ofPopMatrix();
   }
   ofPopStyle();
}

//////////////////////////////////////////////////////////////////////////
// clock

void BespokeSyncSession::UpdateClock()
{
   double now = NowMs();

   if (mRole == Role::Client && mHostConnection != nullptr)
   {
      double interval = mPingsSent < kFastPings ? kPingIntervalFastMs : kPingIntervalMs;
      if (now - mLastPingMs > interval)
      {
         mLastPingMs = now;
         ++mPingsSent;
         SendToHost(MsgType::Ping, Writer().Double(NowMs()).Finish());
      }
   }

   if (mRole == Role::Host && !mClients.empty() && now - mLastAnchorSendMs > kAnchorIntervalMs)
   {
      mLastAnchorSendMs = now;
      Anchor anchor;
      {
         std::lock_guard<std::mutex> lock(mAnchorMutex);
         anchor = mLocalAnchor;
      }
      if (anchor.mValid)
         SendToClients(MsgType::Anchor, Writer().Double(anchor.mHostMs).Double(anchor.mMeasure).Double(anchor.mMsPerBar).Float(anchor.mTempo).Finish());
   }
}

void BespokeSyncSession::OnTransportAdvanced()
{
   //times are when the audio will actually be heard, so machines with different output latency still line up
   double now = NowMs() + GetOutputLatencyMs();
   Role role = mRole;

   if (role == Role::Host)
   {
      std::unique_lock<std::mutex> lock(mAnchorMutex, std::try_to_lock);
      if (lock.owns_lock())
      {
         mLocalAnchor.mHostMs = now;
         mLocalAnchor.mMeasure = TheTransport->GetMeasureTime(gTime);
         mLocalAnchor.mMsPerBar = TheTransport->MsPerBar();
         mLocalAnchor.mTempo = TheTransport->GetTempo();
         mLocalAnchor.mValid = true;
      }
      return;
   }

   if (role != Role::Client || !mClockValid)
      return;

   Anchor anchor;
   {
      std::unique_lock<std::mutex> lock(mAnchorMutex, std::try_to_lock);
      if (!lock.owns_lock())
         return;
      anchor = mRemoteAnchor;
   }
   if (!anchor.mValid)
      return;

   if (TheTransport->GetTempo() != anchor.mTempo)
      TheTransport->SetTempo(anchor.mTempo);

   double hostNow = now + mClockOffsetMs.load();
   double target = anchor.mMeasure + (hostNow - anchor.mHostMs) / anchor.mMsPerBar;
   double local = TheTransport->GetMeasureTime(gTime);
   double msPerBar = TheTransport->MsPerBar();
   double errorMs = (target - local) * msPerBar;
   mTransportErrorMs = mPhaseErrorSmoothed;

   if (fabs(errorMs) > 60)
   {
      //way off (just joined, transport reset, loop jumped): snap
      TheTransport->SetMeasureTime(target);
      mPhaseErrorSmoothed = 0;
      return;
   }

   //otherwise nudge gently, averaging out callback jitter on both machines
   mPhaseErrorSmoothed = mPhaseErrorSmoothed * .9 + errorMs * .1;
   if (fabs(mPhaseErrorSmoothed) > 1.5)
   {
      double correctionMs = mPhaseErrorSmoothed * .05;
      TheTransport->SetMeasureTime(local + correctionMs / msPerBar);
      mPhaseErrorSmoothed -= correctionMs;
   }
}
