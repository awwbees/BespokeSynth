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
//  BespokeSync.cpp
//

#include "BespokeSync.h"
#include "BespokeSyncSession.h"
#include "ModularSynth.h"
#include "UIControlMacros.h"

bool BespokeSync::sHideFromSave = false;
BespokeSync* BespokeSync::sTransportDriver = nullptr;

namespace
{
   constexpr float kControlsHeight = 40;
   constexpr float kLineHeight = 15;
}

BespokeSync::BespokeSync()
: IDrawableModule(330, 100)
{
}

BespokeSync::~BespokeSync()
{
   if (sTransportDriver == this)
      sTransportDriver = nullptr;
}

void BespokeSync::CreateUIControls()
{
   IDrawableModule::CreateUIControls();

   BespokeSyncSession* session = BespokeSyncSession::GetOrCreate();
   mUsername = session->GetUsername();

   UIBLOCK0();
   TEXTENTRY(mUsernameEntry, "username", 15, &mUsername);
   mUsernameEntry->DrawLabel(true);
   UIBLOCK_NEWLINE();
   TEXTENTRY(mConnectAddressEntry, "join", 15, &mConnectAddress);
   mConnectAddressEntry->DrawLabel(true);
   UIBLOCK_SHIFTRIGHT();
   BUTTON(mJoinButton, "go");
   UIBLOCK_SHIFTRIGHT();
   BUTTON(mLeaveButton, "leave");
   ENDUIBLOCK0();

   //each person keeps their own name, it doesn't travel with the patch
   mUsernameEntry->SetShouldSaveState(false);

   mConnectAddressEntry->SetShouldSaveState(false);
}

void BespokeSync::Init()
{
   IDrawableModule::Init();

   BespokeSyncSession* session = BespokeSyncSession::GetOrCreate();
   session->SetUsername(mUsername);

   if (sTransportDriver == nullptr)
   {
      sTransportDriver = this;
      mDrivesTransport = true;
   }
   TheTransport->AddAudioPoller(this);
}

void BespokeSync::Exit()
{
   IDrawableModule::Exit();

   if (sTransportDriver == this)
      sTransportDriver = nullptr;

   BespokeSyncSession* session = BespokeSyncSession::Get();
   if (session == nullptr || session->IsReplacingSession())
      return; //being rebuilt while joining a session, keep the connection

   bool otherSyncModuleExists = false;
   for (auto* module : TheSynth->GetRootContainer()->GetModules())
   {
      if (module != this && !module->IsDeleted() && dynamic_cast<BespokeSync*>(module) != nullptr)
         otherSyncModuleExists = true;
   }
   if (!otherSyncModuleExists)
      BespokeSyncSession::Destroy();
}

void BespokeSync::Poll()
{
   if (sTransportDriver == nullptr && !IsDeleted())
      sTransportDriver = this;
}

void BespokeSync::OnTransportAdvanced(float amount)
{
   if (sTransportDriver != this)
      return;
   if (BespokeSyncSession* session = BespokeSyncSession::Get())
      session->OnTransportAdvanced();
}

void BespokeSync::TextEntryComplete(TextEntry* entry)
{
   BespokeSyncSession* session = BespokeSyncSession::Get();
   if (session == nullptr)
      return;

   if (entry == mUsernameEntry)
   {
      session->SetUsername(mUsername);
      mUsername = session->GetUsername();
   }
   if (entry == mConnectAddressEntry)
      session->Connect(mConnectAddress);
}

void BespokeSync::ButtonClicked(ClickButton* button, double time)
{
   BespokeSyncSession* session = BespokeSyncSession::Get();
   if (session == nullptr)
      return;

   if (button == mJoinButton)
      session->Connect(mConnectAddress);
   if (button == mLeaveButton)
      session->Disconnect();
}

void BespokeSync::LoadLayout(const ofxJSONElement& moduleInfo)
{
   mModuleSaveData.LoadInt("port", moduleInfo, 7878, 1, 65535, K(isTextField));

   SetUpFromSaveData();
}

void BespokeSync::SetUpFromSaveData()
{
   if (BespokeSyncSession* session = BespokeSyncSession::Get())
      session->SetPort(mModuleSaveData.GetInt("port"));
}

void BespokeSync::PostLoadState()
{
   if (BespokeSyncSession* session = BespokeSyncSession::Get())
      session->SetUsername(mUsername);
}

void BespokeSync::GetModuleDimensions(float& width, float& height)
{
   int peerCount = 1;
   int addressLines = 1;
   if (BespokeSyncSession* session = BespokeSyncSession::Get())
   {
      peerCount = std::max(1, (int)session->GetPeers().size());
      if (!session->GetTailscaleAddress().empty())
         ++addressLines;
   }
   width = mWidth;
   height = kControlsHeight + kLineHeight * (1 + addressLines + peerCount) + 4;
}

void BespokeSync::DrawModule()
{
   if (Minimized() || IsVisible() == false)
      return;

   mUsernameEntry->Draw();
   mConnectAddressEntry->Draw();
   mJoinButton->Draw();
   mLeaveButton->Draw();

   BespokeSyncSession* session = BespokeSyncSession::Get();
   if (session == nullptr)
      return;

   float y = kControlsHeight + 10;

   ofPushStyle();

   std::string address = session->GetLocalAddress() + ":" + ofToString(session->GetPort());
   ofSetColor(255, 255, 255);
   DrawTextNormal("your address: " + address, 4, y);
   y += kLineHeight;
   std::string tailscaleAddress = session->GetTailscaleAddress();
   if (!tailscaleAddress.empty())
   {
      ofSetColor(170, 170, 170);
      DrawTextNormal("tailscale: " + tailscaleAddress + ":" + ofToString(session->GetPort()), 4, y);
      y += kLineHeight;
   }

   std::string status = session->GetStatus();
   if (session->GetRole() == BespokeSyncSession::Role::Client && session->GetRoundTripMs() > 0)
      status += " (ping " + ofToString((int)round(session->GetRoundTripMs())) + "ms, transport " + ofToString(session->GetTransportErrorMs(), 1) + "ms)";
   ofSetColor(255, 220, 120);
   DrawTextNormal(status, 4, y);
   y += kLineHeight;

   auto peers = session->GetPeers();
   if (peers.empty())
   {
      BespokeSyncSession::PeerInfo me;
      me.mId = 0;
      me.mName = session->GetUsername();
      me.mIsMe = true;
      peers.push_back(me);
   }
   for (const auto& peer : peers)
   {
      ofFill();
      ofSetColor(BespokeSyncSession::GetPeerColor(peer.mId));
      ofRect(6, y - 8, 7, 7, 1);
      std::string line = peer.mName;
      if (!peer.mIsMe && !peer.mAddress.empty())
         line += " (" + peer.mAddress + ")";
      if (peer.mIsHost)
         line += " [host]";
      if (peer.mIsMe)
         line += " [you]";
      ofSetColor(peer.mIsMe ? ofColor(255, 255, 255) : ofColor(200, 200, 200));
      DrawTextNormal(line, 18, y);
      y += kLineHeight;
   }

   ofPopStyle();
}
