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

   mJoinAnywayButton = new ClickButton(this, "join anyway", 0, 0);
   mCancelJoinButton = new ClickButton(this, "cancel", 0, 0);
   mJoinAnywayButton->SetShowing(false);
   mCancelJoinButton->SetShowing(false);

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
   if (button == mJoinAnywayButton)
      session->ConfirmJoin();
   if (button == mCancelJoinButton)
      session->CancelJoin();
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
   ofVec2f size = LayOutStatus(!K(draw));
   width = size.x;
   height = size.y;
}

void BespokeSync::DrawModule()
{
   if (Minimized() || IsVisible() == false)
      return;

   mUsernameEntry->Draw();
   mConnectAddressEntry->Draw();
   mJoinButton->Draw();
   mLeaveButton->Draw();

   ofPushStyle();
   LayOutStatus(K(draw));
   ofPopStyle();

   mJoinAnywayButton->Draw();
   mCancelJoinButton->Draw();
}

ofVec2f BespokeSync::LayOutStatus(bool draw)
{
   constexpr float kMinWidth = 330;
   constexpr float kSmallText = 11;
   float width = kMinWidth;
   float y = kControlsHeight + 10;

   BespokeSyncSession* session = BespokeSyncSession::Get();
   if (session == nullptr)
      return ofVec2f(width, y);

   auto line = [&](const std::string& text, ofColor color, float x = 4, float size = 13)
   {
      if (draw)
      {
         ofSetColor(color);
         DrawTextNormal(text, x, y, size);
      }
      width = std::max(width, x + GetStringWidth(text, size) + 6);
      y += kLineHeight;
   };

   line("your address: " + session->GetLocalAddress() + ":" + ofToString(session->GetPort()), ofColor(255, 255, 255));
   std::string tailscaleAddress = session->GetTailscaleAddress();
   if (!tailscaleAddress.empty())
      line("tailscale: " + tailscaleAddress + ":" + ofToString(session->GetPort()), ofColor(170, 170, 170));

   std::string status = session->GetStatus();
   if (session->GetRole() == BespokeSyncSession::Role::Client && session->GetRoundTripMs() > 0)
      status += " (ping " + ofToString((int)round(session->GetRoundTripMs())) + "ms, transport " + ofToString(session->GetTransportErrorMs(), 1) + "ms)";
   line(status, ofColor(255, 220, 120));

   const auto& myBuild = BespokeSyncVersion::GetLocalBuildInfo();
   auto peers = session->GetPeers();
   if (peers.empty())
   {
      BespokeSyncSession::PeerInfo me;
      me.mId = 0;
      me.mName = session->GetUsername();
      me.mIsMe = true;
      me.mBuild = myBuild;
      peers.push_back(me);
   }
   for (const auto& peer : peers)
   {
      if (draw)
      {
         ofFill();
         ofSetColor(BespokeSyncSession::GetPeerColor(peer.mId));
         ofRect(6, y - 8, 7, 7, 1);
      }
      std::string text = peer.mName;
      if (!peer.mIsMe && !peer.mAddress.empty())
         text += " (" + peer.mAddress + ")";
      if (peer.mIsHost)
         text += " [host]";
      if (peer.mIsMe)
         text += " [you]";
      line(text, peer.mIsMe ? ofColor(255, 255, 255) : ofColor(200, 200, 200), 18);

      //which build they run, and whether it can read the same saved state as ours
      if (!peer.mBuild.mVersion.empty())
      {
         std::string build = peer.mBuild.Describe();
         ofColor color(150, 150, 150);
         if (!peer.mIsMe)
         {
            if (peer.mBuild.mManifestHash != myBuild.mManifestHash)
            {
               build += ", different save formats";
               color.set(255, 190, 90);
            }
            else if (peer.mBuild.mGitHash == myBuild.mGitHash)
            {
               build += ", same build";
            }
            else
            {
               build += ", compatible";
               color.set(140, 210, 140);
            }
         }
         line(build, color, 30, kSmallText);
      }
   }

   //what won't work with the host's version
   const auto& report = session->GetJoinReport();
   bool awaitingDecision = session->IsAwaitingJoinDecision();
   bool inSession = session->GetRole() == BespokeSyncSession::Role::Joining || session->GetRole() == BespokeSyncSession::Role::Client;
   if (inSession && !report.IsEmpty())
   {
      y += 4;
      float wrapWidth = width - 12;
      auto paragraph = [&](const std::string& text, ofColor color)
      {
         ofRectangle bounds = gFont.GetStringWrapBounds(text, kSmallText, wrapWidth);
         if (draw)
         {
            ofSetColor(color);
            gFont.DrawStringWrap(text, kSmallText, 6, y, wrapWidth);
         }
         y += bounds.height + 5;
      };
      if (awaitingDecision)
         paragraph("joining replaces your patch with the host's, and the host runs a different version:", ofColor(255, 255, 255));
      for (const auto& problem : report.mProblems)
         paragraph(problem, ofColor(255, 130, 110));
      for (const auto& warning : report.mWarnings)
         paragraph(warning, ofColor(255, 220, 120));
   }

   mJoinAnywayButton->SetShowing(awaitingDecision);
   mCancelJoinButton->SetShowing(awaitingDecision);
   if (awaitingDecision)
   {
      mJoinAnywayButton->SetPosition(4, y - 6);
      float buttonW, buttonH;
      mJoinAnywayButton->GetDimensions(buttonW, buttonH);
      mCancelJoinButton->SetPosition(4 + buttonW + 6, y - 6);
      y += buttonH + 2;
   }

   return ofVec2f(width, y - 6);
}
