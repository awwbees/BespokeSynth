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
//  SaveStateRevisions.cpp
//

#include "SaveStateRevisions.h"

#include "ModularSynth.h"
#include "IDrawableModule.h"
#include "ADSR.h"
#include "ADSRDisplay.h"
#include "Canvas.h"
#include "CanvasElement.h"
#include "ChannelBuffer.h"
#include "Checkbox.h"
#include "CodeEntry.h"
#include "Curve.h"
#include "DotGrid.h"
#include "DropdownList.h"
#include "FloatSliderLFOControl.h"
#include "GridController.h"
#include "MidiCapturer.h"
#include "Monome.h"
#include "OscController.h"
#include "QwertyController.h"
#include "RadioButton.h"
#include "RollingBuffer.h"
#include "Sample.h"
#include "Slider.h"
#include "TextEntry.h"
#include "UIGrid.h"

std::vector<std::pair<std::string, int>> SaveStateRevisions::GetFormatRevisions()
{
   return {
      { "savefile", ModularSynth::kSaveStateRev },
      { "modulebase", IDrawableModule::kBaseSaveStateRev },

      //controls
      { "checkbox", Checkbox::kSaveStateRev },
      { "dropdownlist", DropdownList::kSaveStateRev },
      { "floatslider", FloatSlider::kSaveStateRev },
      { "intslider", IntSlider::kSaveStateRev },
      { "radiobutton", RadioButton::kSaveStateRev },
      { "textentry", TextEntry::kSaveStateRev },
      { "codeentry", CodeEntry::kSaveStateRev },
      { "uigrid", UIGrid::kSaveStateRev },
      { "dotgrid", DotGrid::kSaveStateRev },
      { "canvas", Canvas::kSaveStateRev },
      { "adsrdisplay", ADSRDisplay::kSaveStateRev },
      { "gridcontroltarget", GridControlTarget::kSaveStateRev },

      //data saved inside controls and modules
      { "adsr", ADSR::kSaveStateRev },
      { "curve", Curve::kSaveStateRev },
      { "lfosettings", LFOSettings::kSaveStateRev },
      { "sample", Sample::kSaveStateRev },
      { "channelbuffer", ChannelBuffer::kSaveStateRev },
      { "rollingbuffer", RollingBuffer::kSaveStateRev },
      { "canvaselement", CanvasElement::kSaveStateRev },
      { "notecanvaselement", NoteCanvasElement::kSaveStateRev },
      { "samplecanvaselement", SampleCanvasElement::kSaveStateRev },
      { "eventcanvaselement", EventCanvasElement::kSaveStateRev },

      //midicontroller layouts
      { "qwertycontroller", QwertyController::kSaveStateRev },
      { "monome", Monome::kSaveStateRev },
      { "osccontroller", OscController::kSaveStateRev },
      { "midicapturer", MidiCapturerDummyController::kSaveStateRev }
   };
}
