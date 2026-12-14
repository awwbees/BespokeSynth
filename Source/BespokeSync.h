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
//  BespokeSync.h
//
//  Peer-to-peer sync of a whole bespoke session across machines. This module is the ui;
//  the session itself lives in BespokeSyncSession.
//

#pragma once

#include "IDrawableModule.h"
#include "OpenFrameworksPort.h"
#include "TextEntry.h"
#include "ClickButton.h"
#include "Transport.h"

class BespokeSync : public IDrawableModule, public ITextEntryListener, public IButtonListener, public IAudioPoller
{
public:
   BespokeSync();
   virtual ~BespokeSync();
   static IDrawableModule* Create() { return new BespokeSync(); }
   static bool AcceptsAudio() { return false; }
   static bool AcceptsNotes() { return false; }
   static bool AcceptsPulses() { return false; }

   void CreateUIControls() override;
   void Init() override;
   void Exit() override;
   void Poll() override;

   //IAudioPoller
   void OnTransportAdvanced(float amount) override;

   void TextEntryComplete(TextEntry* entry) override;
   void ButtonClicked(ClickButton* button, double time) override;

   bool IsSaveable() override { return !sHideFromSave; }
   bool IsEnabled() const override { return true; }

   void LoadLayout(const ofxJSONElement& moduleInfo) override;
   void SetUpFromSaveData() override;
   void PostLoadState() override;

   //set while capturing the session to send to someone joining, since each peer keeps its own bespokesync module
   static bool sHideFromSave;

private:
   //IDrawableModule
   void DrawModule() override;
   void GetModuleDimensions(float& width, float& height) override;
   //lays out (and with draw, draws) everything below the controls. returns the size it needs
   ofVec2f LayOutStatus(bool draw);

   std::string mUsername;
   TextEntry* mUsernameEntry{ nullptr };
   std::string mConnectAddress;
   TextEntry* mConnectAddressEntry{ nullptr };
   ClickButton* mJoinButton{ nullptr };
   ClickButton* mLeaveButton{ nullptr };
   ClickButton* mJoinAnywayButton{ nullptr };
   ClickButton* mCancelJoinButton{ nullptr };
   bool mDrivesTransport{ false };

   static BespokeSync* sTransportDriver;
};
