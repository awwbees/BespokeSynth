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
//  BespokeSyncSession.h
//
//  The peer-to-peer session behind the bespokesync module. It lives outside of any module so that it
//  survives the module being torn down and rebuilt while joining a session.
//
//  Topology: one host, any number of clients. Clients send their changes to the host. The host applies
//  them in the order they arrive and relays them to every client, so all peers converge on the order the host saw.
//

#pragma once

#include "BespokeSyncNet.h"
#include "BespokeSyncVersion.h"
#include "OpenFrameworksPort.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class IDrawableModule;
class IUIControl;
class ModuleContainer;
class ClickButton;
class MidiController;
class PatchCableSource;
struct MidiNote;
class ofxJSONElement;

class BespokeSyncSession
{
public:
   static BespokeSyncSession* Get() { return sInstance.get(); }
   static BespokeSyncSession* GetOrCreate();
   static void Destroy();

   enum class Role
   {
      Idle,
      Host,
      Connecting,
      Joining,
      Client
   };

   struct PeerInfo
   {
      int mId{ -1 };
      std::string mName;
      std::string mAddress;
      bool mIsHost{ false };
      bool mIsMe{ false };
      BespokeSyncVersion::BuildInfo mBuild;
   };

   ~BespokeSyncSession();

   //called by the bespokesync module
   void SetUsername(const std::string& name);
   const std::string& GetUsername() const { return mUsername; }
   void SetPort(int port);
   int GetPort() const { return mPort; }
   void Connect(const std::string& address);
   void Disconnect();
   void Shutdown();
   bool IsReplacingSession() const { return mReplacingSession; }
   Role GetRole() const { return mRole; }
   std::string GetStatus() const;
   std::vector<PeerInfo> GetPeers() const;
   std::string GetLocalAddress() const;
   std::string GetTailscaleAddress() const; //empty if tailscale isn't running
   static std::string LoadSavedUsername();
   static void SaveUsername(const std::string& name);
   double GetClockOffsetMs() const { return mClockOffsetMs.load(); }
   double GetRoundTripMs() const { return mBestRoundTripMs.load(); }
   double GetTransportErrorMs() const { return mTransportErrorMs.load(); }

   //version differences found when joining. a severe report holds the join until ConfirmJoin() or CancelJoin()
   const BespokeSyncVersion::JoinReport& GetJoinReport() const { return mJoinReport; }
   bool IsAwaitingJoinDecision() const { return mAwaitingJoinDecision; }
   void ConfirmJoin();
   void CancelJoin();

   //called from ModularSynth
   void Poll(); //main thread
   void OnTransportAdvanced(); //audio thread
   void DrawRemoteCursors(); //render thread

   //hooks, see BespokeSyncHooks.h
   void OnControlSet(IUIControl* control);
   void OnButtonClicked(ClickButton* button);
   void MarkModuleDirty(IDrawableModule* module);
   void OnMidiNote(MidiController* controller, const MidiNote& note);
   void OnModuleStateReplaced(IDrawableModule* module);

   static bool IsBespokeSyncModule(IDrawableModule* module);
   static ofColor GetPeerColor(int peerId);
   static std::string GetDefaultUsername();

private:
   BespokeSyncSession();

   using MsgType = BespokeSyncNet::MsgType;
   using Connection = BespokeSyncNet::Connection;

   struct ModuleRecord
   {
      std::string mPath;
      std::string mContainerPath;
      ofVec2f mPosition;
      bool mMinimized{ false };
      ofVec2f mSize; //only for resizable modules, see GetSyncedSize()
   };

   struct RemoteCursor
   {
      int mPeerId{ -1 };
      std::string mName;
      ofVec2f mPos;
      ofVec2f mDrawPos;
      bool mVisible{ false };
      double mLastUpdateMs{ 0 };
   };

   struct ClockSample
   {
      double mRoundTripMs;
      double mOffsetMs;
   };

   struct Anchor
   {
      double mHostMs{ 0 };
      double mMeasure{ 0 };
      double mMsPerBar{ 2000 };
      float mTempo{ 120 };
      bool mValid{ false };
   };

   //connection management
   void StartListening();
   void StopListening();
   void AcceptConnections();
   void ProcessConnector();
   void RemoveDeadConnections();
   void BroadcastPeerList();
   void SetRole(Role role);

   //messaging
   void SendToHost(MsgType type, const juce::MemoryBlock& payload);
   void SendToClients(MsgType type, const juce::MemoryBlock& payload, Connection* except = nullptr);
   //sends a change made on this machine to the rest of the session
   void SendOp(MsgType type, const juce::MemoryBlock& payload, const std::string& key);
   void ProcessIncoming(Connection* connection, BespokeSyncNet::Message& message);
   void HandleHostMessage(Connection* connection, BespokeSyncNet::Message& message);
   void HandleClientMessage(BespokeSyncNet::Message& message);
   //applies a replicated change. returns true if the host should relay it
   bool ApplyOp(MsgType type, const juce::MemoryBlock& payload, int originPeer);
   static bool IsKeyedOp(MsgType type);
   static std::string GetOpKey(MsgType type, const juce::MemoryBlock& payload);

   //joining
   void SendFullSession(Connection* connection);
   void ApplyFullSession(const juce::MemoryBlock& blob);

   //change detection
   void ScanLocalChanges();
   void Rebaseline(bool includeControls);
   void CollectTrackedModules(ModuleContainer* container, std::vector<IDrawableModule*>& out);
   void CollectAllModules(std::vector<IDrawableModule*>& out);
   bool ShouldTrackModule(IDrawableModule* module) const;
   std::string ContainerPath(IDrawableModule* module) const;
   void BaselineModuleControls(IDrawableModule* module);
   void DiffModule(IDrawableModule* module, std::vector<std::pair<MsgType, juce::MemoryBlock>>& ops, std::vector<std::string>& keys);
   bool ShouldSyncControl(IUIControl* control) const;
   static bool IsLocalOnlyControl(IDrawableModule* module, IUIControl* control);
   static bool IsLocalOnlySaveData(IDrawableModule* module, const std::string& property);
   static juce::MemoryBlock CaptureControl(IUIControl* control);
   static juce::MemoryBlock CaptureSnapshotData(IDrawableModule* module);
   static std::string CaptureSaveData(IDrawableModule* module);
   static std::string CaptureCables(PatchCableSource* source);
   static juce::MemoryBlock CaptureCableState(PatchCableSource* source);
   static std::string ChildrenSignature(IDrawableModule* module);
   juce::MemoryBlock BuildModuleCreate(IDrawableModule* module);
   void SendModuleCreate(IDrawableModule* module);
   void SendCablesTargeting(IDrawableModule* module);

   //applying
   void ApplyModuleCreate(juce::MemoryBlock payload);
   void ApplyModuleDelete(const std::string& path);
   void ApplyModuleRename(const std::string& path, const std::string& newName);

   //cursors
   void SendCursor();

   //clock
   void UpdateClock();

   static std::unique_ptr<BespokeSyncSession> sInstance;

   std::atomic<Role> mRole{ Role::Idle };
   std::string mUsername;
   int mPort{ 7878 };
   int mMyPeerId{ 0 };
   int mNextPeerId{ 1 };
   int mHostPeerId{ 0 };
   std::string mStatusMessage;
   bool mReplacingSession{ false };
   bool mBaselined{ false };
   std::string mConnectAddress;

   BespokeSyncNet::Listener mListener;
   bool mListenFailed{ false };
   BespokeSyncNet::Connector mConnector;
   std::unique_ptr<Connection> mHostConnection; //when we're a client
   std::vector<std::unique_ptr<Connection>> mClients; //when we're the host
   std::vector<std::unique_ptr<Connection>> mPendingClients; //connected, waiting for their hello

   mutable std::mutex mPeerMutex;
   std::vector<PeerInfo> mPeers;

   void UpdateInterfaceAddresses() const;
   mutable std::mutex mInterfaceAddressesMutex;
   mutable double mInterfaceAddressesTime{ 0 };
   mutable std::string mLocalAddress;
   mutable std::string mTailscaleAddress;

   //change detection state, main thread only
   std::map<IDrawableModule*, ModuleRecord> mKnownModules;
   std::map<std::string, juce::MemoryBlock> mControlBaseline;
   std::map<std::string, juce::MemoryBlock> mSnapshotDataBaseline;
   std::map<std::string, std::string> mSaveDataBaseline;
   std::map<std::string, std::string> mCableBaseline;
   std::map<std::string, std::string> mChildrenBaseline;
   std::map<std::string, int> mOutstandingOps; //client: keyed ops we sent that the host hasn't echoed back yet
   std::vector<BespokeSyncNet::Message> mDeferredOps; //client: ops that arrived before the full session
   BespokeSyncVersion::JoinReport mJoinReport; //client
   bool mJoinNeedsConfirm{ false }; //client: the host's build can't fully load here, ask before replacing our patch
   bool mAwaitingJoinDecision{ false }; //client: holding mPendingFullSession until the user decides
   juce::MemoryBlock mPendingFullSession;
   std::map<int, BespokeSyncVersion::BuildInfo> mPeerBuilds; //host: each client's build
   std::map<int, BespokeSyncVersion::Manifest> mPeerManifests; //host: each client's save format revisions
   void FinishJoin(const juce::MemoryBlock& fullSession);
   static bool GetSyncedSize(IDrawableModule* module, ofVec2f& size);
   void ClearJoinState();
   int mPollCount{ 0 };

   //filled from any thread
   std::mutex mPendingMutex;
   std::set<IDrawableModule*> mDirtyModules;
   std::vector<std::pair<MsgType, juce::MemoryBlock>> mPendingEvents;
   std::set<IDrawableModule*> mReplacedStateModules;

   //cursors
   mutable std::mutex mCursorMutex;
   std::map<int, RemoteCursor> mRemoteCursors;
   ofVec2f mLastSentCursor{ -99999, -99999 };
   double mLastCursorSendMs{ 0 };

   //clock
   std::mutex mClockMutex;
   std::vector<ClockSample> mClockSamples;
   std::atomic<double> mClockOffsetMs{ 0 };
   std::atomic<double> mBestRoundTripMs{ 0 };
   std::atomic<bool> mClockValid{ false };
   double mLastPingMs{ 0 };
   int mPingsSent{ 0 };
   double mLastAnchorSendMs{ 0 };
   std::mutex mAnchorMutex;
   Anchor mLocalAnchor; //host: written by the audio thread
   Anchor mRemoteAnchor; //client: latest from the host, in host time
   double mPhaseErrorSmoothed{ 0 };
   std::atomic<double> mTransportErrorMs{ 0 };
};
