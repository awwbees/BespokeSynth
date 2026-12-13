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
//  BespokeSyncHooks.h
//
//  Lightweight entry points that the rest of bespoke calls to tell bespokesync about local changes.
//  Everything here is a cheap no-op unless a bespokesync session is active.
//

#pragma once

#include <atomic>

class IUIControl;
class IDrawableModule;
class ClickButton;
class MidiController;
struct MidiNote;

namespace BespokeSyncHooks
{
   extern std::atomic<bool> gSessionActive;
   extern thread_local int tUserInputDepth;
   extern thread_local int tApplyingRemoteDepth;

   //wrap code that handles direct user input (mouse, keyboard, midi controllers, control surfaces),
   //so control changes made inside it get replicated to the other peers
   struct UserInputScope
   {
      UserInputScope() { ++tUserInputDepth; }
      ~UserInputScope() { --tUserInputDepth; }
   };

   //wrap code that applies changes received from another peer, so they don't get sent back out
   struct ApplyingRemoteScope
   {
      ApplyingRemoteScope() { ++tApplyingRemoteDepth; }
      ~ApplyingRemoteScope() { --tApplyingRemoteDepth; }
   };

   inline bool ShouldCapture()
   {
      return gSessionActive.load(std::memory_order_relaxed) && tApplyingRemoteDepth == 0;
   }

   void OnControlSetImpl(IUIControl* control);
   void OnButtonClickedImpl(ClickButton* button);
   void MarkModuleDirtyImpl(IDrawableModule* module);
   void OnMidiNoteImpl(MidiController* controller, const MidiNote& note);
   void OnModuleStateReplacedImpl(IDrawableModule* module);

   //a control's value was set. only counts if it came from user input
   inline void OnControlSet(IUIControl* control)
   {
      if (ShouldCapture() && tUserInputDepth > 0)
         OnControlSetImpl(control);
   }

   //a button was clicked. only counts if it came from user input
   inline void OnButtonClicked(ClickButton* button)
   {
      if (ShouldCapture() && tUserInputDepth > 0)
         OnButtonClickedImpl(button);
   }

   //the user interacted with this module in a way that may have changed its state
   inline void MarkModuleDirty(IDrawableModule* module)
   {
      if (ShouldCapture() && module != nullptr)
         MarkModuleDirtyImpl(module);
   }

   //a note arrived from a hardware midi device
   inline void OnMidiNote(MidiController* controller, const MidiNote& note)
   {
      if (ShouldCapture())
         OnMidiNoteImpl(controller, note);
   }

   //a module's whole state changed in a way that diffing controls won't catch (files dropped onto it, sample dragged into it)
   inline void OnModuleStateReplaced(IDrawableModule* module)
   {
      if (ShouldCapture() && module != nullptr)
         OnModuleStateReplacedImpl(module);
   }
}
